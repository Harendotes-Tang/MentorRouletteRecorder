pragma ComponentBehavior: Bound
import QtQuick

// Items that move between a grid and a list arrangement, with the two-state
// switch (grid icon / list icon and a plate sliding between them) above.
// Each item is a card (`container`) holding a thumbnail: in the grid the
// thumbnail fills the card; in the list the card becomes a full-width row and
// the thumbnail shrinks to a small pill at its left. Items move one after the
// other (`stagger`), each with a slight overshoot.
// Give `delegate` to draw your own item content: it is loaded in every card
// with `index`, `listProgress` (0 grid .. 1 list) and `thumbRect` set on it.
// A click on the switch (or Space while it has the keyboard focus) asks for
// the other arrangement with toggled(listMode); the host writes `listMode`
// back, so its binding stays in place. A host that does not bind `listMode`
// sets `autoToggle: true` and the switch flips it itself. Return, and Space
// while `interactive` is false, go on to the parent. Assistive technology
// reads the switch as `accessibleName`, checked in the list arrangement.
// Usage:
//   MotionLayoutSwitch { width: 150; height: 120; count: 4; listMode: viewList
//                        onToggled: listMode => viewList = listMode }
// Reproduces UI Moments Issue 08, card 15 "Grid / List".
Item {
    id: root

    property bool listMode: false
    property int count: 4
    property int columns: 2
    property string title: ""
    property bool interactive: true
    // True: the switch also writes `listMode` (only for a host that does not bind it).
    property bool autoToggle: false
    // Ring drawn around the switch while it has the keyboard focus.
    property color focusColor: "#8ab4f8"
    // What assistive technology calls the switch; its checked state says
    // whether the list arrangement is on.
    property string accessibleName: "List view"
    property bool switchVisible: true
    // Index whose thumbnail uses `accentColor`; -1 for none.
    property int highlightIndex: 0
    property Component delegate: null

    property color cardColor: "#26272c"
    property color thumbColor: "#55575e"
    property color accentColor: "#e9eaee"
    property color titleColor: "#e9eaee"
    property color switchColor: "#2c2d33"
    property color plateColor: "#e9eaee"
    property color iconColor: "#c9cbd1"
    property color activeIconColor: "#1b1c20"
    property real spacing: 8
    property real headerHeight: 22
    property real rowHeight: 18
    property real rowSpacing: 6
    property real gridItemHeight: 0     // 0 = 70 % of the cell width
    property real cardRadius: 6
    property bool animated: true
    // One item's move, in ms.
    property int duration: 420
    // Delay between consecutive items, in ms.
    property int stagger: 45
    // Plate travel of the switch, in ms.
    property int switchDuration: 160

    readonly property bool presentable: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))
    readonly property bool moving: {
        for (let i = 0; i < items.count; ++i) {
            const item = items.itemAt(i) as LayoutCard
            if (item && item.moving)
                return true
        }
        return false
    }

    // The user asked for this arrangement (true = list).
    signal toggled(bool listMode)

    // Asks for the other arrangement; returns true (a request was sent).
    function toggle() {
        const next = !listMode
        toggled(next)
        if (autoToggle)
            listMode = next
        return true
    }

    implicitWidth: 150
    implicitHeight: headerHeight + spacing + Math.max(gridHeight(), listHeight())

    function cellWidth() {
        return (width - spacing * (columns - 1)) / Math.max(1, columns)
    }
    function cellHeight() {
        return gridItemHeight > 0 ? gridItemHeight : Math.round(cellWidth() * 0.7)
    }
    function gridHeight() {
        const rows = Math.ceil(count / Math.max(1, columns))
        return rows * cellHeight() + Math.max(0, rows - 1) * spacing
    }
    function listHeight() {
        return count * rowHeight + Math.max(0, count - 1) * rowSpacing
    }
    function gridRect(index) {
        const column = index % columns, row = Math.floor(index / columns)
        return { x: column * (cellWidth() + spacing), y: row * (cellHeight() + spacing),
                 w: cellWidth(), h: cellHeight() }
    }
    function listRect(index) {
        return { x: 0, y: index * (rowHeight + rowSpacing), w: width, h: rowHeight }
    }

    Text {
        visible: root.title.length > 0
        y: (root.headerHeight - height) / 2
        text: root.title
        textFormat: Text.PlainText
        font.pixelSize: Math.round(root.headerHeight * 0.45)
        font.weight: Font.DemiBold
        color: root.titleColor
    }

    // The two-state switch: grid icon, list icon, a plate under the chosen one.
    Rectangle {
        id: switcher
        objectName: "motionLayoutSwitch"
        visible: root.switchVisible
        height: root.headerHeight
        width: height * 2 + 2
        x: root.width - width
        radius: height * 0.3
        color: root.switchColor
        activeFocusOnTab: root.interactive && visible
        Accessible.role: Accessible.Button
        Accessible.name: root.accessibleName
        Accessible.checkable: true
        Accessible.checked: root.listMode
        Accessible.onPressAction: if (root.interactive) root.toggle()
        Accessible.onToggleAction: if (root.interactive) root.toggle()
        Keys.onSpacePressed: event => { event.accepted = root.interactive && root.toggle() }
        border.width: activeFocus ? 2 : 0
        border.color: root.focusColor

        Rectangle {
            id: plate
            width: switcher.height - 2
            height: width
            y: 1
            radius: width * 0.3
            color: root.plateColor
            x: root.listMode ? switcher.width - width - 1 : 1
            Behavior on x {
                id: plateSlide
                enabled: root.animated && root.presentable && root.switchDuration > 0
                NumberAnimation { duration: root.switchDuration; easing.type: Easing.OutCubic }
            }
            // A disabled Behavior leaves its running animation going; the
            // still state puts the plate at its end place at once.
            states: State {
                when: !plateSlide.enabled
                PropertyChanges { plate.x: root.listMode ? switcher.width - plate.width - 1 : 1 }
            }
        }

        // Grid icon: four dots.
        Item {
            x: 1; y: 1
            width: switcher.height - 2; height: width
            Repeater {
                model: 4
                Rectangle {
                    id: dot
                    required property int index
                    readonly property real unit: parent.width * 0.16
                    width: unit; height: unit; radius: unit * 0.3
                    x: parent.width / 2 + (index % 2 === 0 ? -unit * 1.25 : unit * 0.25)
                    y: parent.height / 2 + (index < 2 ? -unit * 1.25 : unit * 0.25)
                    color: root.listMode ? root.iconColor : root.activeIconColor
                    Behavior on color { id: dotTint; enabled: root.animated && root.presentable; ColorAnimation { duration: root.switchDuration } }
                    states: State {
                        when: !dotTint.enabled
                        PropertyChanges { dot.color: root.listMode ? root.iconColor : root.activeIconColor }
                    }
                }
            }
        }
        // List icon: three lines.
        Item {
            x: switcher.width - width - 1; y: 1
            width: switcher.height - 2; height: width
            Repeater {
                model: 3
                Rectangle {
                    id: stroke
                    required property int index
                    width: parent.width * 0.42; height: Math.max(1, parent.height * 0.08)
                    x: (parent.width - width) / 2
                    y: parent.height / 2 + (index - 1) * parent.height * 0.17 - height / 2
                    color: root.listMode ? root.activeIconColor : root.iconColor
                    Behavior on color { id: strokeTint; enabled: root.animated && root.presentable; ColorAnimation { duration: root.switchDuration } }
                    states: State {
                        when: !strokeTint.enabled
                        PropertyChanges { stroke.color: root.listMode ? root.activeIconColor : root.iconColor }
                    }
                }
            }
        }
        MouseArea {
            anchors.fill: parent
            enabled: root.interactive
            cursorShape: Qt.PointingHandCursor
            onClicked: root.toggle()
        }
    }

    Item {
        id: area
        y: root.headerHeight + root.spacing
        width: root.width
        height: root.height - y

        Repeater {
            id: items
            model: root.count

            delegate: LayoutCard {}
            component LayoutCard: Item {
                id: card

                required property int index
                // 0 = grid place, 1 = list place; overshoots slightly in between.
                property real listProgress: root.listMode ? 1 : 0
                readonly property bool moving: move.running
                readonly property var from: root.gridRect(index)
                readonly property var to: root.listRect(index)
                readonly property real p: listProgress

                x: from.x + (to.x - from.x) * p
                y: from.y + (to.y - from.y) * p
                width: Math.max(1, from.w + (to.w - from.w) * p)
                height: Math.max(1, from.h + (to.h - from.h) * p)
                z: root.count - index

                Component.onCompleted: listProgress = root.listMode ? 1 : 0
                // A move cut short (hidden, or motion switched off) ends at
                // the card's place at once.
                function settle() {
                    if (move.running && (!root.animated || !root.presentable)) {
                        move.stop()
                        card.listProgress = root.listMode ? 1 : 0
                    }
                }
                Connections {
                    target: root
                    function onAnimatedChanged() { card.settle() }
                    function onPresentableChanged() { card.settle() }
                    function onListModeChanged() {
                        const target = root.listMode ? 1 : 0
                        move.stop()
                        if (!root.animated || !root.presentable || root.duration <= 0) {
                            card.listProgress = target
                            return
                        }
                        wait.duration = card.index * Math.max(0, root.stagger)
                        glide.from = card.listProgress
                        glide.to = target
                        move.start()
                    }
                }
                SequentialAnimation {
                    id: move
                    PauseAnimation { id: wait }
                    NumberAnimation {
                        id: glide
                        target: card
                        property: "listProgress"
                        duration: root.duration
                        easing.type: Easing.OutBack
                        easing.overshoot: 1.1
                    }
                }

                // Thumbnail: fills the card (inset) in the grid, a small pill
                // at the row's left in the list.
                readonly property var thumbRect: {
                    const q = Math.max(0, Math.min(1, p))
                    const inset = 3
                    const gw = width - inset * 2, gh = height - inset * 2
                    const lh = Math.max(4, height * 0.6), lw = lh * 1.9
                    return { x: inset + (Math.max(inset, (height - lh) / 2) - inset) * q,
                             y: inset + ((height - lh) / 2 - inset) * q,
                             width: gw + (lw - gw) * q, height: gh + (lh - gh) * q }
                }

                Rectangle {
                    anchors.fill: parent
                    radius: root.cardRadius
                    color: root.cardColor
                    visible: root.delegate === null
                }
                Rectangle {
                    visible: root.delegate === null
                    x: card.thumbRect.x; y: card.thumbRect.y
                    width: card.thumbRect.width; height: card.thumbRect.height
                    radius: Math.min(root.cardRadius, height / 2)
                    color: card.index === root.highlightIndex ? root.accentColor : root.thumbColor
                }
                Loader {
                    anchors.fill: parent
                    active: root.delegate !== null
                    sourceComponent: root.delegate
                    onLoaded: {
                        if (item.hasOwnProperty("index"))
                            item.index = Qt.binding(() => card.index)
                        if (item.hasOwnProperty("listProgress"))
                            item.listProgress = Qt.binding(() => card.listProgress)
                        if (item.hasOwnProperty("thumbRect"))
                            item.thumbRect = Qt.binding(() => card.thumbRect)
                    }
                }
            }
        }
    }
}
