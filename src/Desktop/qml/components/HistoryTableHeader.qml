pragma ComponentBehavior: Bound

import QtQuick
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// The history table's header (docs/ui-design.md §4.2). Every title sits over
// its column at the x and width the page's layout gives it; the rows read the
// same layout, so header and cells never drift apart.
//
// A click on a title sorts by that column, as before. Holding a title and
// moving sideways lifts it onto a small raised plate, no wider than its text,
// that follows the pointer; the other titles stay over their columns and a line
// across header and rows marks where it will land. The 7 px strip at a title's right edge is the
// width handle (the pointer turns into a split cursor there): dragging it
// resizes the column live, rows included, with a line down the new edge; a
// double click on it returns the column to its default width. Neither drag can
// sort: TapHandler gives its tap up as soon as the pointer travels the drag
// threshold, which is also where the DragHandlers begin, and the handle is a
// MouseArea of its own, so a press on it never reaches the title's handlers.
// A right click anywhere on the header opens the column dialog.
Rectangle {
    id: header

    /// HistoryPage.columnLayout.
    required property var layout
    /// HistoryPage.columnCatalog: key -> { label, sortKey, minimum, ... }.
    required property var catalog
    /// App.historyColumns.
    required property var controller
    property string sortField: ""
    property bool sortAscending: false
    /// x of the first column inside `content`: the row checkbox's 32 px.
    property real columnsOrigin: 32
    /// Height of the rows under the header; the guides are drawn across them.
    property real bodyHeight: 0

    /// A width drag in progress: the page previews this width in its layout.
    property string resizeKey: ""
    property int resizeWidth: 0
    /// The width the dragged column had when the drag began.
    property int resizeFrom: 0
    /// A reorder drag in progress: the title, where it started and where it
    /// would land (indexes among the shown columns), and how far it has moved.
    property string dragKey: ""
    property int dragFrom: -1
    property int dragTo: -1
    property real dragOffset: 0
    /// Where in its cell the carried title was taken hold of; its plate centres there.
    property real dragGrip: 0
    /// The carried title has been let go and is settling into its slot (or back
    /// into its own after a cancel); the order changes when it has landed.
    property bool dropping: false
    property bool dropCommits: false
    /// The carry or width drag in progress was given up (Esc, the window lost the
    /// focus): it springs back when the button is let go and stores nothing.
    property bool dragAbandoned: false

    signal sortRequested(string key)
    signal customizeRequested()

    implicitHeight: {
        let needed = 32
        for (let i = 0; i < titles.count; ++i) {
            const title = titles.itemAt(i)
            if (title && title.width > 0)
                needed = Math.max(needed, Math.ceil(title.implicitHeight) + 4)
        }
        return needed
    }
    color: Theme.eorzea ? Theme.historyHeaderTint : "transparent"

    /// How far the title at \a index is moved by the carry. While a title is carried
    /// the others stay over their columns, so header and rows never drift apart and
    /// nothing slides under the plate; the gap it would land in is only marked (the
    /// drop line, the neighbours leaning away: motion/MotionDragRipple). Once it is
    /// let go the titles open the slot it lands in.
    function shiftFor(index) {
        if (header.dragFrom < 0 || index === header.dragFrom)
            return 0
        const carried = header.layout[header.dragKey]
        if (!carried)
            return 0
        if (!header.dropping)
            return 0
        if (header.dragFrom < header.dragTo && index > header.dragFrom && index <= header.dragTo)
            return -carried.width
        if (header.dragFrom > header.dragTo && index >= header.dragTo && index < header.dragFrom)
            return carried.width
        return 0
    }
    /// The slot the carried title's centre is over: before the first other title
    /// whose centre lies to the right of it, else after the last.
    function dropIndexFor(centreX) {
        const keys = header.layout.keys
        let index = 0
        for (let i = 0; i < keys.length; ++i) {
            if (keys[i] === header.dragKey)
                continue
            const slot = header.layout[keys[i]]
            if (centreX < slot.x + slot.width / 2)
                return index
            ++index
        }
        return index
    }
    /// x of the drop line: the gap before the title that will follow the carried one.
    function dropGuideX() {
        if (header.dragFrom < 0 || header.dragTo === header.dragFrom)
            return 0
        const keys = header.layout.keys
        const carried = header.layout[header.dragKey]
        if (!carried)
            return 0
        let others = 0
        let edge = 0
        for (let i = 0; i < keys.length; ++i) {
            if (keys[i] === header.dragKey)
                continue
            const slot = header.layout[keys[i]]
            const left = slot.x
            if (others === header.dragTo) {
                edge = left
                break
            }
            edge = left + slot.width
            ++others
        }
        return Math.round(content.x + header.columnsOrigin + edge) - 1
    }
    /// How far from its own slot the carried title lands.
    function landingOffset() {
        const carried = header.layout[header.dragKey]
        const target = header.layout[header.layout.keys[header.dragTo]]
        if (!carried || !target || header.dragTo === header.dragFrom)
            return 0
        return (header.dragTo > header.dragFrom ? target.x + target.width - carried.width : target.x) - carried.x
    }
    /// The carried title is let go: it glides into its slot while the others open
    /// it (or everything springs back), then the order changes.
    function releaseDrag(commit) {
        if (header.dragKey.length === 0)
            return
        if (!commit)
            header.dragTo = header.dragFrom
        header.dropCommits = commit
        if (Theme.motionFast <= 0) {
            header.finishDrag()
            return
        }
        header.dropping = true
        header.dragOffset = header.landingOffset()
        dropSettle.restart()
    }
    /// Give up the carry or width drag in progress: nothing is stored. The carried
    /// title stays on its plate over its own slot until the button is let go.
    function abandonDrag() {
        if (header.resizeKey.length > 0) {
            header.dragAbandoned = true
            header.resizeWidth = header.resizeFrom
        }
        if (header.dragKey.length === 0 || header.dropping)
            return
        header.dragAbandoned = true
        header.dragTo = header.dragFrom
        header.dragOffset = 0
    }
    /// The titles are rebuilt (another set of columns is shown, a width changed
    /// elsewhere) while a title is carried or settling: the handler that carried it
    /// may be gone and the indexes measured against the old list, so the carry ends
    /// without a move. A width drag is dropped the same way.
    function dropDragForNewLayout() {
        if (header.resizeKey.length > 0) {
            header.resizeKey = ""
            header.resizeWidth = 0
            header.dragAbandoned = false
        }
        if (header.dragKey.length > 0) {
            header.dropCommits = false
            header.finishDrag()
        }
    }
    function finishDrag() {
        dropSettle.stop()
        const key = header.dragKey
        const to = header.dragTo
        const commit = header.dropCommits
        header.dropping = false
        header.dropCommits = false
        header.dragAbandoned = false
        header.dragKey = ""
        header.dragFrom = -1
        header.dragTo = -1
        header.dragOffset = 0
        header.dragGrip = 0
        // The move rebuilds the titles; let a handler finish its own release first.
        if (commit && key.length > 0)
            Qt.callLater(function() { header.controller.moveTo(key, to) })
    }

    /// Ctrl+Left / Ctrl+Right on a title: its column one place along, the focus kept on it in
    /// the titles the move rebuilds. Without Ctrl the arrow is not the title's.
    function moveByKey(key, to, event) {
        if (!(event.modifiers & Qt.ControlModifier) || to < 0 || to >= titles.count
                || header.dragKey.length > 0 || header.resizeKey.length > 0) {
            event.accepted = false
            return
        }
        // As in finishDrag(): the move rebuilds the titles, this one among them; let its key
        // handler finish first.
        Qt.callLater(function() {
            header.controller.moveTo(key, to)
            Qt.callLater(function() {
                const index = header.controller.visible.indexOf(key)
                const title = index >= 0 ? titles.itemAt(index) : null
                if (title) title.forceActiveFocus(Qt.TabFocusReason)
            })
        })
    }

    Timer {
        id: dropSettle
        interval: Theme.motionFast + 20
        onTriggered: header.finishDrag()
    }
    Connections {
        target: header.controller
        function onLayoutChanged() { header.dropDragForNewLayout() }
    }
    // Esc gives a drag up wherever the focus is; so does the window losing the focus.
    Shortcut {
        sequence: "Esc"
        enabled: (header.dragKey.length > 0 && !header.dropping) || header.resizeKey.length > 0
        onActivated: header.abandonDrag()
    }
    readonly property bool windowActive: !Window.window || Window.window.active
    onWindowActiveChanged: if (!windowActive) header.abandonDrag()
    // Hidden mid-drag (the page left, a dialog took its place): the handler may never hear
    // a release, so the carry or width drag ends here without storing anything.
    onVisibleChanged: if (!visible) header.dropDragForNewLayout()

    // The neighbours of the gap lean away from it, the nearest furthest and first.
    MotionDragRipple {
        id: columnRipple
        objectName: "historyColumnRipple"
        animated: Theme.motion
        amplitude: 8
        dragged: header.dropping ? -1 : header.dragFrom
        gap: header.dragFrom < 0 || header.dropping ? -1
             : (header.dragTo <= header.dragFrom ? header.dragTo : header.dragTo + 1)
    }

    // A right click anywhere on the header: the dialog.
    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: header.customizeRequested()
    }

    Item {
        id: content
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 4

        RunSelectionBox {
            id: selectPage
            objectName: "selectCurrentHistoryPage"
            x: 0
            width: 32
            height: 30
            anchors.verticalCenter: parent.verticalCenter
            checked: Runtime.app.allCurrentHistoryPageChecked
            runs: Runtime.app.runs
            busy: Runtime.app.historyBatchRunning || (!checked && !Runtime.app.historyMigrationReady)
            Accessible.name: qsTr("全选当前页")
            AppToolTip { visible: selectPage.hovered; text: qsTr("全选当前页") }
            onClicked: Runtime.app.setCurrentHistoryPageChecked(checked)
        }

        Repeater {
            id: titles
            // The shown columns, not layout.keys: the layout is recomputed on
            // every pointer move of a width drag, and the titles must stay.
            model: header.controller.visible

            delegate: Item {
                id: cell
                implicitHeight: headerLabel.implicitHeight

                required property string modelData
                required property int index
                readonly property string key: modelData
                readonly property var slot: header.layout[key] || ({ x: 0, width: 0, maximum: 0 })
                readonly property var column: header.catalog[key] || ({ label: key, sortKey: "", minimum: 0 })
                readonly property bool carried: header.dragKey === key
                /// Held in the air: the plate is as wide as the text and sits under
                /// the pointer, so a wide column's title does not cover its neighbours.
                readonly property bool lifted: carried && !header.dropping
                readonly property real plateWidth: lifted ? Math.min(width, Math.ceil(headerLabel.implicitWidth) + 28) : width
                readonly property real plateX: lifted ? Math.max(0, Math.min(width - plateWidth, header.dragGrip - plateWidth / 2)) : 0
                readonly property bool sortable: typeof column.sortKey === "string" && column.sortKey.length > 0
                readonly property bool sorted: sortable && header.sortField === column.sortKey

                x: header.columnsOrigin + slot.x + (carried ? header.dragOffset : header.shiftFor(index))
                // Lifted off the row while it is carried, so it never hides where it will land.
                y: carried && !header.dropping ? -3 : 0
                width: slot.width
                height: parent.height
                z: carried ? 2 : 0
                visible: slot.width > 0
                transform: MotionRippleLean { group: columnRipple; index: cell.index }
                // The others slide while a title is carried; the carried one follows
                // the pointer at once and glides only once it has been let go.
                Behavior on x {
                    enabled: header.dragKey.length > 0 && (!cell.carried || header.dropping)
                    NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic }
                }
                Behavior on y { NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutBack } }

                // From the keyboard as well (review 2026-12-16): a sortable title takes the focus,
                // Space or Enter sorts by it, Ctrl+Left / Ctrl+Right moves its column, and a
                // screen reader hears the title and the order it sorts in.
                activeFocusOnTab: cell.sortable
                Accessible.role: Accessible.ColumnHeader
                Accessible.name: cell.column.label
                Accessible.description: cell.sorted ? (header.sortAscending ? qsTr("升序") : qsTr("降序")) : ""
                Accessible.onPressAction: if (cell.sortable) header.sortRequested(cell.key)
                Keys.onSpacePressed: if (cell.sortable) header.sortRequested(cell.key)
                Keys.onReturnPressed: if (cell.sortable) header.sortRequested(cell.key)
                Keys.onEnterPressed: if (cell.sortable) header.sortRequested(cell.key)
                Keys.onLeftPressed: function(event) { header.moveByKey(cell.key, cell.index - 1, event) }
                Keys.onRightPressed: function(event) { header.moveByKey(cell.key, cell.index + 1, event) }

                Rectangle {
                    objectName: "historyColumnFocus_" + cell.key
                    anchors.fill: parent
                    radius: Theme.radiusS
                    color: "transparent"
                    border.width: 2
                    border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
                    visible: cell.activeFocus
                }

                // The raised plate under a carried title.
                Rectangle {
                    objectName: "historyColumnPlate_" + cell.key
                    x: cell.plateX
                    y: 2
                    width: cell.plateWidth
                    height: parent.height - 5
                    visible: cell.carried
                    radius: Theme.radiusS
                    color: Theme.surfaceRaised
                    border.width: 1
                    border.color: Theme.eorzea ? Theme.gold3 : Theme.accent
                }

                Text {
                    id: headerLabel
                    objectName: "historyColumnHeader_" + cell.key
                    x: cell.plateX + 2
                    width: Math.max(0, cell.plateWidth - 2 - (cell.sorted && !cell.lifted ? 18 : 2))
                    height: parent.height
                    text: cell.column.label
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    // workbench `.table th`: t5, regular, text-3.
                    color: Theme.eorzea
                           ? Theme.gold
                           : (cell.sorted ? Theme.accent : Theme.textMuted)
                    font.pixelSize: Theme.fs(12)
                    font.weight: Theme.eorzea ? Font.Bold : Font.Normal
                    font.letterSpacing: Theme.eorzea ? 0.7 : 0
                    wrapMode: Text.Wrap
                }

                Image {
                    visible: cell.sorted && !cell.lifted
                    anchors.right: parent.right
                    anchors.rightMargin: 4
                    anchors.verticalCenter: parent.verticalCenter
                    width: 12
                    height: 12
                    objectName: "historySortArrow_" + cell.key
                    // One arrow, turned to point up for an ascending order. UI Moments
                    // card 28 (motion/MotionSortArrow, which needs QtQuick.Shapes and is
                    // not vendored): a half turn of 220 ms, always counter-clockwise.
                    source: Lucide.source("arrow-down", headerLabel.color)
                    rotation: header.sortAscending ? 180 : 0
                    Behavior on rotation { enabled: Theme.motion; RotationAnimation { duration: Theme.motionMedium; direction: RotationAnimation.Counterclockwise; easing.type: Easing.InOutCubic } }
                    sourceSize: Qt.size(24, 24)
                    Accessible.ignored: true
                }

                // A click (press and release within the drag threshold) sorts.
                // The tap is given up by the handler itself once the pointer
                // travels the threshold, so a carry never sorts.
                TapHandler {
                    enabled: cell.sortable
                    onTapped: header.sortRequested(cell.key)
                }

                // Holding the title and moving sideways carries it.
                DragHandler {
                    id: reorder
                    objectName: "historyColumnDrag_" + cell.key
                    target: null
                    xAxis.enabled: true
                    yAxis.enabled: false
                    enabled: header.resizeKey.length === 0 && !header.dropping
                    cursorShape: Qt.ClosedHandCursor
                    // The page scrolls vertically; a sideways drag is never a flick.
                    // Neither drag of the header approves a takeover by the other.
                    grabPermissions: PointerHandler.CanTakeOverFromItems
                                     | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                    onActiveChanged: {
                        if (!active)
                            return
                        header.dragAbandoned = false
                        header.dragKey = cell.key
                        header.dragFrom = cell.index
                        header.dragTo = cell.index
                        header.dragOffset = 0
                        header.dragGrip = reorder.centroid.pressPosition.x
                    }
                    // Decided on the grab, not on `active`: Qt turns `active` off before it
                    // says whether the grab ended in a release or was cancelled (the window
                    // hidden, the header hidden), and only a release moves the column.
                    onGrabChanged: function(transition, point) {
                        if (header.dragKey !== cell.key || header.dropping)
                            return
                        if (transition === PointerDevice.UngrabExclusive)
                            header.releaseDrag(!header.dragAbandoned && header.dragTo !== header.dragFrom)
                        else if (transition === PointerDevice.CancelGrabExclusive)
                            header.releaseDrag(false)
                    }
                    onTranslationChanged: {
                        if (!active || header.dragKey !== cell.key || header.dragAbandoned)
                            return
                        const slot = header.layout[cell.key]
                        if (!slot)
                            return
                        // The plate stays within the columns' width.
                        const left = slot.x + cell.plateX
                        const limit = Math.max(0, header.layout.available - cell.plateWidth)
                        header.dragOffset = Math.max(-left, Math.min(limit - left, translation.x))
                        header.dragTo = header.dropIndexFor(left + header.dragOffset + cell.plateWidth / 2)
                    }
                }

                // The width handle at the right edge. A MouseArea, so a press on
                // it belongs to the handle alone: the title's tap and carry
                // handlers never see it, and a double click here cannot sort.
                MouseArea {
                    id: resizeHandle
                    objectName: "historyColumnResize_" + cell.key
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: 7
                    visible: !cell.carried
                    hoverEnabled: true
                    cursorShape: Qt.SplitHCursor
                    // 双击: the column goes back to its default width.
                    onDoubleClicked: header.controller.setWidth(cell.key, 0)

                    readonly property bool resizing: header.resizeKey === cell.key

                    // The edge, shown under the pointer and while dragging.
                    Rectangle {
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        width: resizeHandle.resizing ? 2 : 1
                        height: parent.height - 10
                        visible: resizeHandle.containsMouse || resizeHandle.resizing
                        color: resizeHandle.resizing
                               ? (Theme.eorzea ? Theme.gold : Theme.accent)
                               : Theme.borderStrong
                    }
                    DragHandler {
                        id: resize
                        objectName: "historyColumnResizeDrag_" + cell.key
                        target: null
                        xAxis.enabled: true
                        yAxis.enabled: false
                        enabled: header.dragKey.length === 0
                        cursorShape: Qt.SplitHCursor
                        grabPermissions: PointerHandler.CanTakeOverFromItems
                                         | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                        property int startWidth: 0
                        property int narrowest: 0
                        property int widest: 0
                        onActiveChanged: {
                            if (active) {
                                const slot = header.layout[cell.key]
                                header.dragAbandoned = false
                                resize.startWidth = slot ? Math.round(slot.width) : 0
                                resize.narrowest = Math.max(header.controller.minimumWidth, cell.column.minimum || 0)
                                // Never below what is on screen: a column the
                                // window has squeezed can still be dragged
                                // narrower, and does not jump when touched.
                                resize.widest = Math.max(resize.narrowest, resize.startWidth, slot ? slot.maximum : 0)
                                // Width first: the layout previews the pair as soon as the key is set.
                                header.resizeWidth = resize.startWidth
                                header.resizeFrom = resize.startWidth
                                header.resizeKey = cell.key
                            }
                        }
                        // As for the carry: only a release stores the width. A drag that ends
                        // where it began, is cancelled or was given up stores nothing.
                        onGrabChanged: function(transition, point) {
                            if (header.resizeKey !== cell.key)
                                return
                            if (transition !== PointerDevice.UngrabExclusive
                                    && transition !== PointerDevice.CancelGrabExclusive)
                                return
                            const key = header.resizeKey
                            const width = header.resizeWidth
                            const stores = transition === PointerDevice.UngrabExclusive && !header.dragAbandoned
                            header.resizeKey = ""
                            header.resizeWidth = 0
                            header.dragAbandoned = false
                            if (!stores || width <= 0 || width === resize.startWidth)
                                return
                            header.controller.setWidth(key, width)
                        }
                        onTranslationChanged: {
                            if (!active || header.resizeKey !== cell.key)
                                return
                            if (header.dragAbandoned) {
                                header.resizeWidth = resize.startWidth
                                return
                            }
                            header.resizeWidth = Math.round(Math.max(resize.narrowest,
                                                                     Math.min(resize.widest, resize.startWidth + translation.x)))
                        }
                    }
                }
            }
        }
    }

    // Where the carried title will land: a faint line across header and rows, in
    // the gap its neighbours lean away from. Never over the title's own slot.
    MotionDropLine {
        objectName: "historyColumnDropGuide"
        animated: Theme.motion
        shown: header.dragKey.length > 0 && !header.dropping && header.dragTo !== header.dragFrom
        position: header.dropGuideX() + 1
        y: 0
        length: header.height + header.bodyHeight
        z: 3
        color: Qt.rgba(Theme.textPrimary.r, Theme.textPrimary.g, Theme.textPrimary.b, 0.22)
    }

    // The new right edge of the column being resized, across header and rows.
    Rectangle {
        objectName: "historyColumnResizeGuide"
        readonly property var slot: header.resizeKey.length > 0 ? header.layout[header.resizeKey] : null
        visible: slot !== null && slot !== undefined
        x: slot ? Math.round(content.x + header.columnsOrigin + slot.x + slot.width) - 1 : 0
        y: 0
        width: 2
        height: header.height + header.bodyHeight
        z: 3
        color: Theme.eorzea ? Theme.gold : Theme.accent
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: Theme.eorzea ? Theme.gold3 : Theme.border
    }
}
