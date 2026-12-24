pragma ComponentBehavior: Bound

import QtQuick

// Records for a Repeater that keeps every record's item while only their order
// changes. A JS-array model rebuilds all of its items whenever it is assigned,
// which for the share image is every glyph outline of fifty notes; here the
// Repeater's model is `order`, one row per record holding its key, and a new
// order of the same records only moves rows.
//
//     KeyedRows { id: rows; records: <array>; view: repeater }
//     Repeater {
//         id: repeater
//         model: rows.order
//         delegate: Item { required property string key; property var record: rows.byKey[key] || ({}) }
//     }
QtObject {
    id: root

    /// The records in the order they are shown.
    property var records: []
    /// The member of a record that names it. Records without one, or sharing one,
    /// are told apart by position: their items then follow positions, not records.
    property string keyRole: "run_id"
    /// The Repeater showing `order`.
    property Repeater view: null
    /// One row per record, in order: { key }.
    readonly property ListModel order: ListModel {}
    /// The records by key, for the delegates.
    property var byKey: ({})
    /// The Repeater's items in the order of the records. Set once they are all
    /// there, never item by item: whatever follows them is redone only once.
    property list<Item> items
    property bool syncing: false

    onRecordsChanged: root.sync()

    function sync() {
        const list = root.records || []
        let keys = []
        let lookup = ({})
        for (let i = 0; i < list.length; ++i) {
            const value = list[i] ? list[i][root.keyRole] : undefined
            const key = value === undefined || value === null ? "" : String(value)
            if (key.length === 0 || lookup[key] !== undefined) {
                keys = []
                break
            }
            keys.push(key)
            lookup[key] = list[i]
        }
        if (keys.length !== list.length) {
            lookup = ({})
            for (let position = 0; position < list.length; ++position) {
                keys[position] = "#" + position
                lookup[keys[position]] = list[position]
            }
        }
        let same = keys.length === root.order.count
        for (let index = 0; same && index < keys.length; ++index)
            same = lookup[root.order.get(index).key] !== undefined
        root.syncing = true
        if (same) {
            root.byKey = lookup
            for (let target = 0; target < keys.length; ++target) {
                let from = target
                while (root.order.get(from).key !== keys[target]) ++from
                if (from !== target) root.order.move(from, target, 1)
            }
        } else {
            root.items = []
            root.order.clear()
            root.byKey = lookup
            if (keys.length > 0) root.order.append(keys.map(key => ({ key: key })))
        }
        root.syncing = false
        root.collect()
    }
    function collect() {
        const found = []
        for (let i = 0; root.view && i < root.view.count; ++i) {
            const item = root.view.itemAt(i)
            if (item) found.push(item)
        }
        root.items = found
    }

    // A Repeater that was not complete when the records came builds its items later.
    readonly property Connections viewItems: Connections {
        target: root.view
        function onItemAdded(index: int) {
            if (!root.syncing && index === root.view.count - 1) root.collect()
        }
    }
}
