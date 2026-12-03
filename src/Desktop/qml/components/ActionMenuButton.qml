pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// A button that opens a short menu of actions, each with a short explanation.
AppButton {
    id: control

    /// [{ head, items: [{ key, icon, label, sub, code }] }]; `code`, when given, is shown as
    /// typed in a small monospace chip in place of the icon (the macro editor's 插入 menu).
    readonly property Item windowFocusItem: Window.window ? Window.window.activeFocusItem : null
    property var groups: []
    property real menuWidth: 288
    readonly property alias menu: popup
    signal picked(string key, var item)

    // The chevron sits after the label, so the button can still lead with an icon of its own.
    trailingIconName: "chevron-down"
    // Open until the menu starts to leave: during its exit (motion/MotionDropdownExit) it is
    // still visible but disabled, and a click on the button opens it again.
    readonly property bool menuShowing: popup.visible && popup.enabled
    // The chevron turns over while the menu is open (card 32: half a turn, back as soon as
    // the menu starts to leave); a button with another mark keeps it still.
    trailingIconRotation: menuShowing && trailingIconName === "chevron-down" ? 180 : 0
    Accessible.role: Accessible.ButtonMenu
    onClicked: menuShowing ? popup.close() : popup.open()
    onVisibleChanged: if (!visible) popup.close()

    // The entries resolve top to bottom as the menu opens (card 32), counted across groups;
    // with `entryCount` a long menu opens in the same time as a short one.
    property bool rowsRevealing: false
    function rowOf(groupIndex, entryIndex) {
        let row = entryIndex
        for (let index = 0; index < groupIndex && index < control.groups.length; ++index)
            row += (control.groups[index].items || []).length
        return row
    }
    readonly property int entryCount: control.rowOf(control.groups.length, 0)
    Timer {
        id: rowRevealWindow
        interval: Theme.motionListReveal
        onTriggered: control.rowsRevealing = false
    }

    Popup {
        id: popup
        x: control.width - width
        y: placement.above ? -height - placement.gap : control.height + placement.gap
        property PopupPlacement placement: PopupPlacement { id: placement; anchor: control; popup: popup; gap: 5 }
        width: control.menuWidth
        padding: 4
        focus: true
        modal: false
        dim: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        // UI Moments 08, card 32: grows out of the button's edge (below it, right edges
        // aligned) while fading in; shrinks back toward it while fading out. During the
        // exit the menu is disabled (MotionDropdownExit): its entries cannot be chosen
        // again and the wheel reaches what lies beneath. `enabled` stays unbound for that.
        transformOrigin: placement.above ? Popup.BottomRight : Popup.TopRight
        enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
        exit: MotionDropdownExit { animated: Theme.motion; duration: Theme.motionControl }
        // The item that had the keys before the menu opened (the button, or an editor the
        // button did not take them from) gets them back as the menu starts to leave, as Qt
        // itself does once the exit has played; keys are not lost in between.
        property Item focusBefore: null
        onAboutToShow: {
            placement.place(implicitHeight)
            // Emitted before the menu takes the focus, so this is never one of its entries.
            popup.focusBefore = control.windowFocusItem
            popup.hotEntry = null
            control.rowsRevealing = Theme.motion
            if (Theme.motion)
                rowRevealWindow.restart()
        }
        onAboutToHide: {
            const before = popup.focusBefore
            popup.focusBefore = null
            if (before && before.visible && control.visible)
                before.forceActiveFocus(Qt.PopupFocusReason)
        }
        // The entry the pointer or the keys are on: only that entry's plate is lit, so a
        // plate never stays on an entry the pointer left while another has the keys.
        property Item hotEntry: null
        background: Rectangle {
            id: menuFrame
            radius: Theme.radiusS
            color: Theme.surface
            border.color: Theme.eorzea ? Theme.gold3 : Theme.border
            border.width: 1
        }

        height: Math.min(implicitHeight, placement.room)
        // A menu taller than the room beside its button is cut to that room and scrolls inside.
        contentItem: Flickable {
            id: menuViewport
            objectName: "actionMenuViewport"
            implicitWidth: menuColumn.implicitWidth
            implicitHeight: menuColumn.implicitHeight
            contentWidth: width
            contentHeight: menuColumn.implicitHeight
            clip: contentHeight > height
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: menuViewport.interactive ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }

            ColumnLayout {
                id: menuColumn
                width: menuViewport.width
                spacing: 0

                Repeater {
                    model: control.groups

                    delegate: ColumnLayout {
                        id: group
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        spacing: 0

                        Rectangle {
                            visible: group.index > 0
                            Layout.fillWidth: true
                            Layout.topMargin: 4
                            Layout.bottomMargin: 4
                            implicitHeight: 1
                            color: Theme.border
                        }
                        Text {
                            renderType: Theme.bodyRenderType
                            visible: !!group.modelData.head
                            Layout.fillWidth: true
                            Layout.margins: 8
                            Layout.bottomMargin: 4
                            textFormat: Text.PlainText
                            text: group.modelData.head || ""
                            color: Theme.textSecondary
                            font.pixelSize: Theme.fs(12)
                            font.weight: Font.DemiBold
                        }

                        Repeater {
                            model: group.modelData.items

                            // The entries resolve top to bottom as the menu opens (card 32).
                            delegate: MotionRowReveal {
                                id: entryRow
                                required property var modelData
                                required property int index
                                row: group ? control.rowOf(group.index, index) : 0
                                count: control.entryCount
                                shown: popup.visible
                                animated: Theme.motion && control.rowsRevealing
                                Layout.fillWidth: true
                                implicitWidth: entry.implicitWidth
                                implicitHeight: entry.implicitHeight

                                Button {
                                    id: entry
                                    readonly property var modelData: entryRow.modelData
                                    anchors.fill: parent
                                    padding: 8
                                    focusPolicy: Qt.StrongFocus
                                    Accessible.name: modelData.label
                                    onClicked: {
                                        popup.close()
                                        control.picked(modelData.key, modelData)
                                    }
                                    // UI Moments 08, card 32: each entry has its own plate; the
                                    // entry the pointer or the keys reach fades its plate in while
                                    // the one they left fades out (motion/MotionRowHighlight).
                                    onHoveredChanged: if (hovered) popup.hotEntry = entry
                                    onActiveFocusChanged: if (activeFocus) popup.hotEntry = entry
                                    background: MotionRowHighlight {
                                        objectName: "actionMenuRowHighlight"
                                        radius: Theme.radiusXs
                                        color: Theme.fill
                                        active: popup.hotEntry === entry && (entry.hovered || entry.activeFocus)
                                        animated: Theme.motion
                                    }
                                    contentItem: RowLayout {
                                        spacing: 10
                                        Image {
                                            visible: !entry.modelData.code
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 2
                                            Layout.preferredWidth: 14
                                            Layout.preferredHeight: 14
                                            source: Lucide.source(entry.modelData.icon || "", Theme.textSecondary)
                                            sourceSize: Qt.size(28, 28)
                                        }
                                        Rectangle {
                                            visible: !!entry.modelData.code
                                            Layout.alignment: Qt.AlignTop
                                            Layout.preferredWidth: 76
                                            implicitHeight: codeText.implicitHeight + 2
                                            radius: Theme.radiusXs
                                            color: Theme.fill
                                            Text {
                                                id: codeText
                                                anchors.centerIn: parent
                                                textFormat: Text.PlainText
                                                text: entry.modelData.code || ""
                                                color: Theme.blue
                                                font.family: Theme.monoFamily
                                                font.pixelSize: Theme.fs(12)
                                            }
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 1
                                            Text {
                                                renderType: Theme.bodyRenderType
                                                Layout.fillWidth: true
                                                textFormat: Text.PlainText
                                                elide: Text.ElideRight
                                                ElideTip {}
                                                text: entry.modelData.label
                                                color: Theme.textPrimary
                                                font.pixelSize: Theme.fs(13)
                                            }
                                            // The explanation wraps: a longer translation keeps its end.
                                            Text {
                                                objectName: entry.modelData.key ? "actionMenuSub_" + entry.modelData.key : ""
                                                renderType: Theme.bodyRenderType
                                                visible: !!entry.modelData.sub
                                                Layout.fillWidth: true
                                                textFormat: Text.PlainText
                                                wrapMode: Text.WordWrap
                                                text: entry.modelData.sub || ""
                                                color: Theme.textSecondary
                                                font.pixelSize: Theme.fs(12)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
