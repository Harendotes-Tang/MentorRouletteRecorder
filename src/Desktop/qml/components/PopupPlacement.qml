import QtQuick

// Where a dropdown, menu or picker opens against its trigger, decided each time
// it is about to show (the window may have been resized, the page scrolled):
// below the trigger when it fits there, otherwise on the side with more room,
// keeping `edge` px from the window's edge. `room` is the height that side
// offers, for a list that can scroll. While the popup is open, scrolling the
// page its trigger sits in closes it: attention has gone back to the page, and
// a panel that followed its trigger would end up over the fixed bars.
//
//     Popup {
//         y: placement.above ? -height - placement.gap : trigger.height + placement.gap
//         transformOrigin: placement.above ? Popup.Bottom : Popup.Top
//         onAboutToShow: placement.place(implicitHeight)
//     }
QtObject {
    id: root

    /// The trigger the popup hangs from.
    property Item anchor: null
    /// The popup, closed when the trigger's page scrolls.
    property var popup: null
    property real gap: 4
    property real edge: 16
    /// The popup opens above the trigger.
    property bool above: false
    /// Height available on the chosen side.
    property real room: 100000
    /// The scrolling page the trigger sits in, if any.
    property Item scroller: null

    function place(wantedHeight) {
        if (!root.anchor)
            return
        const windowHeight = root.anchor.Window.height
        if (!(windowHeight > 0))
            return
        const top = root.anchor.mapToItem(null, 0, 0).y
        const below = windowHeight - (top + root.anchor.height) - root.gap - root.edge
        const up = top - root.gap - root.edge
        root.above = wantedHeight > below && up > below
        root.room = Math.max(96, root.above ? up : below)
        let item = root.anchor.parent
        while (item && !(item.contentY !== undefined && item.flickableDirection !== undefined))
            item = item.parent
        root.scroller = item
    }

    property Connections scrollWatch: Connections {
        target: root.scroller
        enabled: !!root.popup && root.popup.visible
        function onContentYChanged() { root.popup.close() }
    }
}
