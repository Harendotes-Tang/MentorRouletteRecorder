import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// `.input`: an inset well with a gold focus ring (eorzea); workbench's 30 px
// surface field with a neutral-300 frame and an accent focus ring (classic).
TextField {
    renderType: Theme.bodyRenderType
    id: control

    focusPolicy: Qt.TabFocus
    selectByMouse: true
    implicitHeight: Theme.eorzea ? 32 : 30
    color: Theme.textPrimary
    placeholderTextColor: Theme.textMuted
    font.pixelSize: Theme.fs(13)
    leftPadding: searchField ? 30 : 10
    rightPadding: 10 + 20 * clearReveal

    /// A search box: a magnifier leads the field and takes the focus colour while the
    /// field is being typed in, and once there is text a clear button slides in at the
    /// end. Clearing counts as an edit (textEdited), so a field that stores what is
    /// typed stores the empty text too.
    property bool searchField: false
    readonly property bool clearShown: searchField && text.length > 0 && enabled && !readOnly
    // Animated only while it can be seen (a hidden window or item lands at once), as AppButton does.
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)
    property real clearReveal: clearShown ? 1 : 0
    Behavior on clearReveal { enabled: Theme.motion && control.feedbackVisible;
        NumberAnimation { duration: Theme.motionControl; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
    }
    function clearSearch() {
        clear()
        textEdited()
        forceActiveFocus()
    }
    Image {
        objectName: "searchFieldIcon"
        visible: control.searchField
        x: 10
        anchors.verticalCenter: parent.verticalCenter
        width: 14
        height: 14
        sourceSize: Qt.size(28, 28)
        source: !visible ? "" : Lucide.source("search", control.activeFocus ? (Theme.eorzea ? Theme.gold : Theme.accent)
                                                                          : Theme.textSecondary)
    }
    Item {
        id: clearButton
        objectName: "searchFieldClear"
        visible: control.clearReveal > 0
        width: 20
        height: 20
        // Slides in from the field's edge; the icon is not text, so it may fade.
        x: control.width - 6 - width + 8 * (1 - control.clearReveal)
        anchors.verticalCenter: parent.verticalCenter
        opacity: control.clearReveal
        Accessible.role: Accessible.Button
        Accessible.name: qsTr("清除")
        Accessible.onPressAction: control.clearSearch()
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: Theme.fill
            visible: clearHover.hovered
        }
        Image {
            anchors.centerIn: parent
            width: 12
            height: 12
            sourceSize: Qt.size(24, 24)
            source: clearButton.visible ? Lucide.source("x", Theme.textSecondary) : ""
        }
        HoverHandler { id: clearHover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: control.clearSearch() }
    }

    /// An example a player may take as it is: Tab on the empty field enters it
    /// (owner's request B3-2). Only for free-text reason and note fields; in a
    /// number or configuration field an example would be wrong data. Such a field
    /// ends its placeholder with exampleHint, so the shortcut can be found.
    property string exampleText: ""
    readonly property string exampleHint: qsTr("（按 Tab 填入）")

    // A read-only field scrolls to the end of its text by default, which hides
    // the beginning of a long path.
    onTextChanged: if (readOnly) Qt.callLater(function() { cursorPosition = 0 })

    // insert() is the path typing takes: a binding on text stays in place, the
    // change can be undone, and whatever reacts to the text sees it as typed.
    // Shift+Tab, a field that holds text, and a Tab while an input method is
    // composing all move focus as before.
    Keys.onTabPressed: function(event) {
        event.accepted = control.exampleText.length > 0 && control.length === 0
                         && control.preeditText.length === 0 && !control.readOnly
                         && event.modifiers === Qt.NoModifier
        if (!event.accepted)
            return
        control.insert(0, control.exampleText)
        control.cursorPosition = control.length
    }

    background: Rectangle {
        radius: Theme.radiusS
        color: Theme.eorzea
               ? (Theme.dark ? "#47000000" : "#8cffffff")
               : (control.enabled && !control.readOnly ? Theme.surface : Theme.fill)
        border.width: 1
        border.color: control.activeFocus
                      ? (Theme.eorzea ? Theme.gold : Theme.accent)
                      : (control.hovered && control.enabled
                         ? Theme.neutral400
                         : (Theme.eorzea ? Theme.border : Theme.neutral300))
        // `.input:hover:not(:focus)`: neutral-400 in both styles, faded on --dur.
        Behavior on border.color { ColorAnimation { duration: Theme.motionControl } }

        // The focus ring of `.input:focus-visible`.
        Rectangle {
            anchors.fill: parent
            anchors.margins: -2
            radius: parent.radius + 2
            visible: Theme.eorzea && control.activeFocus
            color: "transparent"
            border.width: 2
            border.color: Theme.accentMuted
        }

        // workbench `.input:focus-visible`: 3 px accent-100 ring outside the frame.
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
}
