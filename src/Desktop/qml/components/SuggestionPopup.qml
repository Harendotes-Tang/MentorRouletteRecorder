import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// Keep focus on the field. Close immediately so the next click reaches
// the editor. The owner supplies either a small column or a virtual list.
Popup {
    id: panel
    required property Item field
    property alias gap: placement.gap
    readonly property int rowHeight: 30
    readonly property int stagger: 50
    readonly property int span: 120
    readonly property int openDuration: 220
    property real openStep: stagger
    property real closeStep: stagger
    function stepFor(rows) {
        return rows > 1 ? Math.min(stagger, span / (rows - 1)) : 0
    }

    property PopupPlacement positioner: PopupPlacement { id: placement; anchor: panel.field; popup: panel }
    parent: field
    width: field.width
    y: placement.above ? -height - gap : field.height + gap
    padding: 4
    focus: false
    modal: false
    dim: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
    transformOrigin: placement.above ? Popup.Bottom : Popup.Top
    enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
    onAboutToShow: placement.place(248)
    background: Rectangle {
        radius: Theme.radiusS
        color: Theme.surface
        border.color: Theme.eorzea ? Theme.gold3 : Theme.border
    }
}
