import QtQuick
import MentorRecorder 1.0

// One plate for a group of options of which one is chosen, laid out in one row or in
// several (a wrapping row of chips, a grid of cards, a list of rows): it glides from the
// option chosen before to the one chosen now - across, down or diagonally - stretching on
// the way and landing a touch past it before it settles (UI Moments 08, card 02 "Day
// Picker": motion/MotionSelectionSlide with the kit's own duration, lag and curve).
//
// Place it in an item that does not lay out its children (not a Layout, Flow or Grid),
// under the options, and name the options' root as `scope`:
//     Item { Layout.fillWidth: true; implicitHeight: cards.implicitHeight
//         ChoiceGlide { id: cardGlide; scope: cards }
//         GridLayout { id: cards; width: parent.width
//             Repeater { model: …; PickSurface { glide: cardGlide; selected: … } } } }
// `chosen` is the first visible item under `scope` whose `glide` is this one and whose
// `selected`, `checked` or `chosen` is true; bind it yourself for other options.
//
// An option on the plate draws no chosen plate of its own. Its own fill would hide the
// plate passing beneath it, so it carries a ChoiceGlideWindow, which draws the part of the
// plate over it (PickChip and PickSurface do both when given `glide`). `coverOf(option)`
// is the share of the option under the plate now (0-1), across and down, so a label takes
// its chosen colour as the plate arrives. The plate takes the chosen option's
// `plateRadius`, `plateBorderWidth` and `plateBorderColor` when it declares them.
MotionSelectionSlide {
    id: glide

    property Item scope: null
    property Item chosen: glide.findChosen(glide.scope)
    // The option the plate stands for. When the choice moves, the old option's flag may
    // clear before the new one's is set, so for a moment no option is chosen; a plate that
    // hid for that moment would land at once instead of gliding. So an option is taken up
    // at once, and "none" only once the change has settled (on the next turn).
    property Item current: null
    // The current option's box in this plate's parent, kept up to date with the layout.
    readonly property rect chosenBox: glide.boxOf(glide.current)
    // The option the plate was last placed for: a new one glides, the same one that moves
    // or resizes (a chip widening for its tick, a row reflowing) is followed in place.
    property Item placedFor: null

    function optionStyle(name, fallback) {
        return glide.current && name in glide.current ? glide.current[name] : fallback
    }

    animated: Theme.motion
    shown: glide.current !== null && glide.chosenBox.width > 0 && glide.chosenBox.height > 0
    radius: glide.optionStyle("plateRadius", Theme.radiusS)
    color: Theme.accentMuted
    border.width: glide.optionStyle("plateBorderWidth", 0)
    border.color: glide.optionStyle("plateBorderColor", Theme.accent)

    function findChosen(item) {
        if (!item)
            return null
        const children = item.children
        for (let index = 0; index < children.length; ++index) {
            const child = children[index]
            if (child === glide)
                continue
            if (child.glide === glide) {
                if (child.visible && (child.selected === true || child.checked === true || child.chosen === true))
                    return child
                continue
            }
            const found = glide.findChosen(child)
            if (found)
                return found
        }
        return null
    }

    // `item`'s box in this plate's parent. Reads the geometry of every item between them,
    // so a binding on it follows a layout that moves any of them.
    function boxOf(item) {
        const frame = glide.parent
        if (!item || !frame)
            return Qt.rect(0, 0, 0, 0)
        Theme.trackBindingDependency(frame.width)
        Theme.trackBindingDependency(frame.height)
        for (let step = item; step && step !== frame; step = step.parent) {
            Theme.trackBindingDependency(step.x)
            Theme.trackBindingDependency(step.y)
        }
        const at = item.mapToItem(frame, 0, 0)
        return Qt.rect(at.x, at.y, item.width, item.height)
    }

    // Share (0-1) of `item` under the plate now, across and down.
    function coverOf(item) {
        if (!item || !glide.visible)
            return 0
        const box = glide.boxOf(item)
        if (box.width <= 0 || box.height <= 0)
            return 0
        const down = Math.min(glide.bottomEdge, box.y + box.height) - Math.max(glide.topEdge, box.y)
        return glide.cover(box.x, box.width) * Math.max(0, Math.min(1, down / box.height))
    }

    function adopt() {
        glide.current = glide.chosen
    }

    function place() {
        const box = glide.chosenBox
        const fresh = glide.current !== glide.placedFor
        glide.placedFor = glide.current
        // Targets not yet taken up: MotionSelectionSlide retargets on the next turn.
        const pending = glide.targetX !== glide.toLeft || glide.targetY !== glide.toTop
            || glide.targetX + glide.targetWidth !== glide.toRight
            || glide.targetY + glide.targetHeight !== glide.toBottom
        if (!glide.glides || (!fresh && !pending)) {
            // At once: without motion (also in this very frame), or the same option moved.
            // A glide under way keeps its progress and only its end follows the option.
            glide.toLeft = box.x
            glide.toRight = box.x + box.width
            glide.toTop = box.y
            glide.toBottom = box.y + box.height
        }
        glide.targetX = box.x
        glide.targetY = box.y
        glide.targetWidth = box.width
        glide.targetHeight = box.height
    }

    onChosenChanged: {
        if (glide.chosen)
            glide.adopt()
        else
            Qt.callLater(glide.adopt)
    }
    onChosenBoxChanged: glide.place()
    Component.onCompleted: { glide.adopt(); glide.place() }
}
