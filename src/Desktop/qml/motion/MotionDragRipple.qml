import QtQuick

// Drag-to-reorder where the neighbours make room like a ripple: the items on
// both sides of the drop line lean away from it, the nearest furthest and
// first. After "Drag-to-reorder with ripple displacement" (vibedesign.tips,
// no. 005). Counting n from the line (0 = the item touching it), item n leans
//     amplitude * falloff^n      (10, 7, 4.9 ... px)
// and sets off `stagger` * n ms later.
//
// One MotionDragRipple per list holds where the line is; each item carries a
// MotionRippleLean as (one of) its transforms, and a MotionDropLine marks the gap:
//
//     MotionDragRipple { id: ripple; animated: <motion allowed>
//                        dragged: <index being carried, -1>; gap: <line before this index, -1> }
//     delegate: Item {
//         transform: MotionRippleLean { group: ripple; index: model.index /* vertical: true */ }
//     }
//
// The host keeps its own drag handling: the carried item follows the pointer
// lifted off the list (above a row; pulled aside and at about 90% in a
// vertical list) and its old slot closes up; on release the item takes the gap
// and `gap` goes back to -1, which lets every neighbour spring home. Leans are
// transforms only, never layout. With `animated` false nothing leans and the
// line alone marks the gap.
QtObject {
    id: root

    property bool animated: true
    /// Index of the item being carried, -1 when none. It never leans.
    property int dragged: -1
    /// The drop line sits just before the item at this index (count = after the last); -1 = no line.
    property int gap: -1
    /// The nearest item's lean: about 10 for icons, 8 for cards.
    property real amplitude: 10
    property real falloff: 0.7
    /// Delay between one item and the next one out.
    property int stagger: 24
    /// A lean smaller than this is not worth an animation.
    property real smallest: 0.5
    /// The line would sit on the carried item's own slot: nothing to show, nothing leans.
    readonly property bool ownSlot: root.dragged >= 0 && (root.gap === root.dragged || root.gap === root.dragged + 1)
    readonly property bool active: root.gap >= 0 && !root.ownSlot

    /// Items between `index` and the line, not counting the carried one; -1 when it does not lean.
    function rank(index) {
        if (!root.active || index < 0 || index === root.dragged)
            return -1
        const before = index < root.gap
        let steps = before ? root.gap - 1 - index : index - root.gap
        if (root.dragged >= 0 && (before ? root.dragged > index && root.dragged < root.gap
                                         : root.dragged >= root.gap && root.dragged < index))
            steps -= 1
        return steps
    }

    /// Signed lean along the list's axis: negative before the line, positive after it.
    function offsetFor(index) {
        const steps = root.rank(index)
        if (!root.animated || steps < 0)
            return 0
        const lean = root.amplitude * Math.pow(root.falloff, steps)
        if (lean < root.smallest)
            return 0
        return index < root.gap ? -lean : lean
    }

    function delayFor(index) {
        const steps = root.rank(index)
        return steps < 0 ? 0 : steps * root.stagger
    }
}
