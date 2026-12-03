pragma ComponentBehavior: Bound
import QtQuick
import MentorRecorder 1.0

// Put inside a Text that elides: while the pointer rests on text that is
// actually cut, the whole text shows in the application's tool tip. Text that
// fits gets no tip. `floating` is for the statistics float, whose tips need a
// window of their own (OverlayToolTip).
Item {
    id: root

    /// The Text whose cut-off content is shown; its parent by default.
    property Text target: parent as Text
    property bool floating: false
    /// What the tip says, when it is not simply the text itself.
    property string full: root.target ? root.target.text : ""
    /// False where something else already explains the text (a button with its own tip).
    property bool active: true
    readonly property bool cut: root.active && !!root.target && root.target.truncated === true

    anchors.fill: parent

    HoverHandler { id: hover }
    Loader {
        active: hover.hovered && root.cut
        sourceComponent: root.floating ? floatingTip : windowTip
    }
    Component {
        id: windowTip
        AppToolTip { parent: root; visible: true; text: root.full }
    }
    Component {
        id: floatingTip
        OverlayToolTip { parent: root; visible: true; text: root.full }
    }
}
