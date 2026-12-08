pragma ComponentBehavior: Bound

import QtQuick

// A bottom sheet over a host area: a scrim darkens the area while the sheet
// rises from the bottom edge, overshoots a little and settles; closing drops it
// quickly. Put it over the page it covers (anchors.fill) and give the sheet its
// content as children; without children it shows the card's share sheet
// ("Share to", a row of round targets that pop in one after another, a cancel
// bar). `showTrigger` adds a pill button at the bottom of the area that opens
// it, as on the card; a click on the scrim (or Esc) asks to close it.
// The host owns `open`: triggerClicked() asks to open, scrimClicked() to close,
// and the sheet leaves `open` alone, so a binding on it survives. A host that
// does not bind `open` sets `autoToggle: true` and the sheet writes it itself.
// Usage: MotionBottomSheet { anchors.fill: page; open: sharing; onScrimClicked: sharing = false
//            onTriggerClicked: sharing = true; Column { … } }
// Reproduces UI Moments Issue 08, card 20 "Bottom Sheet": the sheet rises in
// ~300 ms to ~6 % of its travel past its rest, settles by ~750 ms; the scrim
// dims the page to about half; the four targets pop in 50 ms apart from ~100 ms;
// after ~0.7 s open the sheet falls out in ~150 ms and the scrim lifts with it.
Item {
    id: root

    property bool open: false
    // True: clicks on the trigger and the scrim also set `open` (only for a host
    // that does not bind it). False (default): they only emit their signals.
    property bool autoToggle: false
    property real sheetHeight: Math.round(height * 0.72)
    property color sheetColor: "#2a2b30"
    property real radius: 14
    property bool showHandle: true
    property color handleColor: "#55585f"
    property color scrimColor: "black"
    property real scrimOpacity: 0.45
    property int openDuration: 650
    property int closeDuration: 170
    // Overshoot of the rise (Easing.OutBack); 0 rises without passing its rest.
    property real overshoot: 1.0
    // The card's own content, used while the sheet is given no children.
    property string title: "Share to"
    property int targets: 4
    property var targetColors: ["#f2f3f5", "#8a8d94", "#6b6e75", "#a4a7ad"]
    property color titleColor: "#f2f3f5"
    property color barColor: "#3a3b41"
    property int targetStagger: 50
    // Trigger button.
    property bool showTrigger: false
    property string triggerText: "Share"
    property color triggerColor: "#f2f3f5"
    property color triggerTextColor: "#1c1d21"
    property font font: Qt.font({ pixelSize: 11, weight: Font.DemiBold })
    property bool animated: true
    // Ring drawn around the trigger while it has the keyboard focus.
    property color focusColor: "#8ab4f8"
    // 0 = hidden below the area, 1 = at rest (passes 1 while overshooting).
    property real progress: 0
    readonly property bool moving: rise.running || fall.running
    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    default property alias sheetData: body.data
    property bool _ready: false

    signal scrimClicked()
    signal triggerClicked()

    implicitWidth: 160
    implicitHeight: 200

    // Each returns false (nothing asked) when the sheet already is in that state.
    function requestOpen() {
        if (root.open)
            return false
        root.triggerClicked()
        if (root.autoToggle) root.open = true
        return true
    }
    function requestClose() {
        if (!root.open)
            return false
        root.scrimClicked()
        if (root.autoToggle) root.open = false
        return true
    }

    // Esc asks to close the open sheet. Opening moves the keyboard focus into
    // the sheet's body, a focus scope: to the content item that declares
    // `focus: true`, or to the body itself, so the content's own keys come
    // first and Esc then reaches the sheet. Closing hands a focus still inside
    // the body back to the trigger (to the sheet without one). Esc on a closed
    // sheet goes on to the parent.
    Keys.onEscapePressed: event => { event.accepted = root.requestClose() }

    Component.onCompleted: { progress = open ? 1 : 0; _ready = true }
    onOpenChanged: {
        if (open)
            body.forceActiveFocus()
        else if (body.activeFocus && trigger.visible)
            trigger.forceActiveFocus()
        else if (body.activeFocus)
            root.forceActiveFocus()
        rise.stop(); fall.stop()
        if (!_ready || !animated || !presentable) {
            progress = open ? 1 : 0
            return
        }
        if (open) rise.start()
        else fall.start()
    }
    onAnimatedChanged: if (!animated && moving) { rise.stop(); fall.stop(); progress = open ? 1 : 0 }
    onPresentableChanged: if (!presentable && moving) { rise.stop(); fall.stop(); progress = open ? 1 : 0 }

    NumberAnimation {
        id: rise
        target: root; property: "progress"; to: 1
        duration: root.openDuration
        easing.type: Easing.OutBack; easing.overshoot: root.overshoot
    }
    NumberAnimation {
        id: fall
        target: root; property: "progress"; to: 0
        duration: root.closeDuration
        easing.type: Easing.InCubic
    }

    // The sheet's own parts, kept out of the default property (which feeds the sheet's body).
    children: [ Item {
        id: frame
        anchors.fill: parent
        // Trigger, under the scrim like the rest of the page.
        Rectangle {
            id: trigger
            objectName: "motionSheetTrigger"
            visible: root.showTrigger
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Math.round(root.height * 0.07)
            width: Math.round(root.width * 0.82)
            height: Math.max(22, Math.round(root.height * 0.12))
            radius: 8
            color: press.pressed ? Qt.darker(root.triggerColor, 1.12) : root.triggerColor
            // Out of the Tab chain under the open sheet, where Space does nothing.
            activeFocusOnTab: visible && !root.open
            Accessible.role: Accessible.Button
            Accessible.name: root.triggerText
            Accessible.onPressAction: root.requestOpen()
            // Space opens; Return is left to the host, like Qt's Button.
            Keys.onSpacePressed: event => { event.accepted = root.requestOpen() }
            border.width: activeFocus ? 2 : 0
            border.color: root.focusColor
            Text {
                anchors.centerIn: parent
                text: root.triggerText
                textFormat: Text.PlainText
                Accessible.ignored: true
                font: root.font
                color: root.triggerTextColor
            }
            MouseArea {
                id: press
                anchors.fill: parent
                onClicked: root.requestOpen()
            }
        }

        Rectangle {
            anchors.fill: parent
            color: root.scrimColor
            opacity: root.scrimOpacity * Math.max(0, Math.min(1, root.progress))
            visible: opacity > 0
            MouseArea {
                anchors.fill: parent
                enabled: root.open
                onClicked: root.requestClose()
            }
        }

        Item {
            anchors.fill: parent
            clip: true
            Rectangle {
                id: sheet
                width: root.width
                // Taller than shown so the overshoot never lifts its bottom edge.
                height: root.sheetHeight + root.radius * 2
                y: root.height - root.sheetHeight * root.progress
                visible: root.progress > 0
                radius: root.radius
                color: root.sheetColor
                MouseArea { anchors.fill: parent }

                Rectangle {
                    visible: root.showHandle
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 6
                    width: Math.round(root.width * 0.16)
                    height: 3
                    radius: 1.5
                    color: root.handleColor
                }

                // A focus scope, so content that declares `focus: true` keeps
                // it when the open sheet takes the keyboard focus.
                FocusScope {
                    id: body
                    x: 0
                    y: root.showHandle ? 14 : 8
                    width: parent.width
                    height: root.sheetHeight - y
                }

                // The card's share sheet, while the host gives no content.
                Item {
                    id: fallback
                    visible: body.children.length === 0
                    x: 12
                    y: body.y
                    width: parent.width - 24
                    height: body.height
                    readonly property real dot: Math.min(22, (width - 3 * 6) / Math.max(1, root.targets))
                    Text {
                        id: heading
                        text: root.title
                        textFormat: Text.PlainText
                        font: root.font
                        color: root.titleColor
                    }
                    Row {
                        id: targetsRow
                        y: heading.height + 6
                        spacing: 6
                        Repeater {
                            model: root.targets
                            delegate: Rectangle {
                                id: bubble
                                required property int index
                                width: fallback.dot
                                height: fallback.dot
                                radius: width / 2
                                color: root.targetColors[index % Math.max(1, root.targetColors.length)]
                                property real pop: 1
                                scale: pop
                                Connections {
                                    target: root
                                    function onOpenChanged() {
                                        if (root.open && root.animated && root.presentable) {
                                            bubble.pop = 0
                                            popIn.restart()
                                        } else if (root.open) {
                                            bubble.pop = 1
                                        }
                                    }
                                    // Hidden or with motion switched off mid-pop: full size at once.
                                    function onAnimatedChanged() { bubble.settle() }
                                    function onPresentableChanged() { bubble.settle() }
                                }
                                function settle() {
                                    if (popIn.running && (!root.animated || !root.presentable)) {
                                        popIn.stop()
                                        bubble.pop = 1
                                    }
                                }
                                SequentialAnimation {
                                    id: popIn
                                    PauseAnimation { duration: 100 + bubble.index * root.targetStagger }
                                    NumberAnimation { target: bubble; property: "pop"; to: 1; duration: 220; easing.type: Easing.OutBack }
                                }
                            }
                        }
                    }
                    Rectangle {
                        y: targetsRow.y + fallback.dot + 8
                        width: parent.width
                        height: Math.max(14, fallback.dot * 0.8)
                        radius: 6
                        color: root.barColor
                    }
                }
            }
        }
    } ]
}
