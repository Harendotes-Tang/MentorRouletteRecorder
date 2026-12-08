pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

Button {
    id: control
    property string iconName: ""
    property bool selected: false
    property bool invalid: false
    property real menuWidth: 280
    readonly property color filterAccent: invalid ? Theme.red : (Theme.dark ? "#ff9365" : "#ba350b")
    readonly property bool windowActive: !Window.window || (Window.window.visible && Window.window.visibility !== Window.Minimized)
    readonly property color filterTint: Theme.dark ? "#36251f" : "#f7e5dc"
    readonly property alias menu: filterPopup
    /// The panel's content. It sits in a scrolling viewport: a panel taller than
    /// the room beside its button is cut to that room and scrolls inside.
    property Item menuContent: null
    onMenuContentChanged: control.adoptMenuContent()
    Component.onCompleted: control.adoptMenuContent()
    function adoptMenuContent() {
        if (!menuContent || menuContent.parent === menuViewport.contentItem)
            return
        menuContent.parent = menuViewport.contentItem
        menuContent.width = Qt.binding(function() { return menuViewport.width })
    }
    // The panel has no exit (see the Popup), so it is open exactly while it is visible.
    readonly property bool menuShowing: filterPopup.visible
    // The chosen entry's place in the panel's list, from the top: the button's text rolls
    // up to a choice further down and down to one further up (motion/MotionValueRoll).
    // A button whose text is not one entry of a list keeps 0 and rolls up.
    property int valueOrder: 0
    // UI Moments 08, card 32: the panel's rows resolve top to bottom as it opens. A row
    // takes part by being a MotionRowReveal { row: index; count: <rows in the list>;
    // shown: control.rowsShown; animated: Theme.motion && control.rowsRevealing }: with the
    // count every panel opens in the same time, however many rows it has. Rows made while
    // the panel is already open (a search narrowing the list) are simply there.
    readonly property bool rowsShown: filterPopup.visible
    property bool rowsRevealing: false
    Timer {
        id: rowRevealWindow
        interval: Theme.motionListReveal
        onTriggered: control.rowsRevealing = false
    }
    implicitHeight: Theme.eorzea ? 32 : 30
    implicitWidth: Math.ceil(contentItem.implicitWidth) + leftPadding + rightPadding
    leftPadding: 10
    rightPadding: 10
    focusPolicy: Qt.StrongFocus
    Accessible.name: text
    onClicked: menuShowing ? filterPopup.close() : filterPopup.open()
    onVisibleChanged: if (!visible) filterPopup.close()
    onEnabledChanged: if (!enabled) filterPopup.close()
    onWindowActiveChanged: if (!windowActive) filterPopup.close()
    background: Rectangle {
        radius: Theme.radiusS
        color: Theme.eorzea
               ? (Theme.dark ? "#47000000" : "#8cffffff")
               : (control.enabled ? Theme.surface : Theme.fill)
        border.color: control.invalid ? Theme.red
                      : control.activeFocus ? (Theme.eorzea ? Theme.gold : Theme.accent)
                      : control.hovered && control.enabled ? Theme.neutral400
                      : Theme.eorzea ? Theme.border : Theme.neutral300
        border.width: 1
        Behavior on border.color { ColorAnimation { duration: Theme.motionControl } }
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: parent.radius + 3
            visible: !Theme.eorzea && control.activeFocus
            color: "transparent"
            border.width: 3
            border.color: Theme.accentMuted
        }
    }
    contentItem: RowLayout {
        spacing: 6
        Image {
            Layout.preferredWidth: 14; Layout.preferredHeight: 14
            source: Lucide.source(control.iconName, control.selected ? control.filterAccent : Theme.textSecondary)
            sourceSize: Qt.size(28, 28)
        }
        // The button's value rolls to a new choice (motion/MotionValueRoll). The button is
        // as wide as its new text at once; the old one leaves inside that width. A text
        // changed by the page rather than in the panel, or by another 界面语言, is shown at once.
        MotionValueRoll {
            id: label
            objectName: "filterValueRoll"
            Layout.fillWidth: true
            Layout.preferredWidth: Math.ceil(labelMetrics.advanceWidth)
            Layout.preferredHeight: implicitHeight
            text: control.text
            order: control.valueOrder
            font.pixelSize: Theme.fs(13)
            color: Theme.textPrimary
            animated: Theme.motion && !rollHold.running
                      && (label.rolling || filterPopup.visible || control.activeFocus || control.hovered)
        }
        TextMetrics { id: labelMetrics; font: label.font; text: control.text }
        Image {
            Layout.preferredWidth: 12; Layout.preferredHeight: 12
            source: Lucide.source("chevron-down", Theme.eorzea ? Theme.gold : Theme.textSecondary)
            sourceSize: Qt.size(24, 24)
            // Card 32's chevron (motion/MotionChevron): half a turn through "pointing left"
            // in ~200 ms, back as soon as the panel closes; unseen it is at its angle at once.
            rotation: control.menuShowing ? 180 : 0
            Behavior on rotation { enabled: Theme.motion && control.visible && control.windowActive; NumberAnimation { duration: Theme.motionControl; easing.type: Easing.OutCubic } }
        }
    }
    Timer { id: rollHold; interval: 100 }
    Connections {
        target: Theme
        function onLangRevisionChanged() { rollHold.restart() }
    }
    Popup {
        id: filterPopup
        x: control.width - width
        y: filterPlacement.above ? -height - filterPlacement.gap : control.height + filterPlacement.gap
        property PopupPlacement placement: PopupPlacement { id: filterPlacement; anchor: control; popup: filterPopup; gap: 5 }
        width: control.menuWidth
        height: Math.min(implicitHeight, filterPlacement.room)
        padding: 12
        contentItem: Flickable {
            id: menuViewport
            objectName: "filterMenuViewport"
            implicitWidth: control.menuContent ? control.menuContent.implicitWidth : 0
            implicitHeight: control.menuContent ? control.menuContent.implicitHeight : 0
            contentWidth: width
            contentHeight: control.menuContent ? control.menuContent.implicitHeight : 0
            clip: contentHeight > height
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: menuViewport.interactive ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
        }
        focus: true
        modal: false
        dim: false
        // UI Moments 08, card 32: grows out of the button's edge (below it, right edges
        // aligned) while fading in. It closes at once, as StyledComboBox's list does: a
        // Popup still fading out takes every press inside its outline, so a click on what
        // the panel covered would be lost. `enabled` stays unbound: MotionDropdownEnter sets it.
        transformOrigin: filterPlacement.above ? Popup.BottomRight : Popup.TopRight
        enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        onAboutToShow: {
            filterPlacement.place(implicitHeight)
            control.hotRow = null
            control.rowsRevealing = Theme.motion
            if (Theme.motion)
                rowRevealWindow.restart()
        }
        // As it starts to show, not once the entrance has played: see DateField.
        onVisibleChanged: if (visible && control.menuContent) control.menuContent.forceActiveFocus(Qt.PopupFocusReason)
        // As it closes, the keys go back to the button.
        onAboutToHide: if (control.visible) control.forceActiveFocus(Qt.PopupFocusReason)
        background: Rectangle {
            id: panelFrame
            radius: Theme.radiusS
            color: Theme.surface
            border.color: Theme.eorzea ? Theme.gold3 : Theme.border
            border.width: 1
        }
    }
    // The panel row under the pointer or the keys. Rows set it from onHoveredChanged /
    // onActiveFocusChanged and light their own plate only while they are it (UI Moments 08,
    // card 32: the new row's plate fades in while the old one's fades out, each in its
    // place - motion/MotionRowHighlight, objectName "filterRowHighlight").
    property Item hotRow: null
}
