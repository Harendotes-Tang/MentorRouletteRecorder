import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// One activation path for scrolling history and statistics rows.
// AbstractButton handles Space, accessible presses and cancellation on drag.
AbstractButton {
    id: row
    // Omit when the page already follows all focused children.
    property Flickable viewport: null

    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    padding: 0
    Accessible.name: text
    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) row.click() }
    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) row.click() }

    // A long ranking can push the following table off screen. Reveal only the
    // focused row, without jumping to the start or moving the view on hover.
    onActiveFocusChanged: if (activeFocus && viewport) Theme.revealControl(viewport, row)
    background: Rectangle {
        color: row.hovered ? (Theme.eorzea ? Theme.fill : Theme.insetBackground) : "transparent"
        border.width: row.activeFocus ? 2 : 0
        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
    }
}
