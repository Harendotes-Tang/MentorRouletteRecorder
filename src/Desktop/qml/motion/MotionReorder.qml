import QtQuick

// Rows that keep their identity across a re-sort slide from where they were to
// where they are now, even when the view rebuilds every row (a JS-array model).
// Call capture() with the rows before the order changes and play() with the
// rows after it. A row is any Item with `motionKey` (a stable string, empty for
// rows that should not travel) and `motionSlide` (a MotionSlide).
// Reproduces UI Moments Issue 08, card 28 "Sort Table": rows set off one after
// another in their new order, top first, `stagger` ms apart, and the bottom
// row lands last.
QtObject {
    id: root

    property bool animated: true
    // A row never travels further than this: one that came from far outside
    // the view arrives from just beyond its edge.
    property real maxTravel: 320
    // Delay between rows, counted in the new order from the top; 0 = together.
    property int stagger: 40
    // No row waits longer than this, however long the list.
    property int maxStagger: 200
    property var positions: Object.create(null)

    function capture(rows, origin) {
        const seen = Object.create(null)
        for (let index = 0; index < rows.length; ++index) {
            const row = rows[index]
            if (row && row.motionKey)
                seen[row.motionKey] = row.y - origin
        }
        positions = seen
    }

    // Returns how many rows were set in motion.
    function play(rows, origin) {
        const before = positions
        positions = Object.create(null)
        if (!animated)
            return 0
        const travelling = []
        for (let index = 0; index < rows.length; ++index) {
            const row = rows[index]
            if (!row || !row.motionKey || !row.motionSlide || before[row.motionKey] === undefined)
                continue
            const distance = Math.max(-maxTravel, Math.min(maxTravel, before[row.motionKey] - (row.y - origin)))
            if (distance !== 0)
                travelling.push({ row: row, distance: distance })
        }
        travelling.sort((a, b) => a.row.y - b.row.y)
        for (let rank = 0; rank < travelling.length; ++rank)
            travelling[rank].row.motionSlide.from(travelling[rank].distance, Math.min(maxStagger, rank * stagger))
        return travelling.length
    }
}
