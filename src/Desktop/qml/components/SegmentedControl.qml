pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// `.seg` / `.seg-opt`: an inset track of radio-like options. Classic uses the
// workbench fill track with 2 px padding; the chosen option is a surface chip
// (dark: fill-2) with a divider ring and accent text at 600. An option may carry
// a Lucide `icon` drawn before its label in the label's colour.
Rectangle {
    id: root

    property var options: []
    property var currentValue
    // Compact selectors divide the available width evenly and grow vertically
    // for a translated label that wraps (the narrow statistics window).
    property bool compact: false

    signal activated(var value)
    /// Option that emitted the last activated(); the theme reveal centres on it.
    property Item activatedOption: null

    // 从其他页面定位设置时，只移动焦点，不改变当前选项。
    function focusSelectedOption() {
        const option = selectionPlate.chosen
        if (option && option.enabled)
            option.forceActiveFocus(Qt.TabFocusReason)
    }

    function selectNeighbor(index, direction) {
        const count = optionRepeater.count
        if (count < 2) return
        const next = optionRepeater.itemAt((index + direction + count) % count) as Button
        if (!next || !next.enabled) return
        next.forceActiveFocus(Qt.TabFocusReason)
        next.click()
    }

    // Qt Basic's own horizontal padding (padding 6 + 2); the chosen / resting
    // options move off it by +3 / -2 px.
    readonly property real optionPadding: compact ? 3 : 8
    readonly property bool hasSelection: selectionPlate.chosen !== null

    // Every option at its natural width plus the track's 2 px inset. A caller
    // with a fixed width takes the larger of the two, so a longer translation
    // ("Week" / "Month") is not squeezed into the Chinese option's room.
    readonly property real naturalWidth: optionRow.implicitWidth + 4

    implicitHeight: compact ? Math.max(32, optionRow.implicitHeight + 4) : (Theme.eorzea ? 30 : 28)
    radius: Theme.radiusS
    color: Theme.eorzea
           ? (Theme.dark ? "#47000000" : "#66ffffff")
           : Theme.fill
    border.width: Theme.eorzea ? 1 : 0
    border.color: Theme.border

    // The chosen option's plate (UI Moments card 02, motion/MotionSelectionSlide):
    // one plate glides from the old option to the new one, stretching on the way
    // and landing a touch past it, and each label takes its "chosen" colour as
    // the plate covers it. Classic: a surface chip (dark: fill-2) with a divider
    // ring; eorzea: the game's dark tab plate (Theme.tabActive*).
    MotionSelectionSlide {
        id: selectionPlate
        objectName: "segmentSelectionPlate"
        // Found from the value itself, not from the options' `current` flags: those update
        // one after another, and a moment with no option chosen would hide the plate and
        // make it land at once instead of gliding.
        readonly property Item chosen: {
            for (let index = 0; index < optionRepeater.count; ++index) {
                const option = optionRepeater.itemAt(index)
                if (option && root.options[index].value === root.currentValue)
                    return option
            }
            return null
        }
        animated: Theme.motion
        shown: chosen !== null
        targetX: chosen ? optionRow.x + chosen.x : 0
        targetY: chosen ? optionRow.y + chosen.y : 0
        targetWidth: chosen ? chosen.width : 0
        targetHeight: chosen ? chosen.height : 0
        radius: Theme.radiusXs
        color: Theme.eorzea ? "transparent" : (Theme.dark ? Theme.fillStrong : Theme.surface)
        border.width: 1
        border.color: Theme.eorzea ? Theme.tabActiveBorder : Theme.border

        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, parent.radius - 1)
            visible: Theme.eorzea
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.tabActiveTop }
                GradientStop { position: 1.0; color: Theme.tabActiveBottom }
            }
        }
    }

    RowLayout {
        id: optionRow

        anchors.fill: parent
        anchors.margins: 2
        spacing: 2

        Repeater {
            id: optionRepeater
            model: root.options

            delegate: Button {
                id: option
                readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)

                required property var modelData
                required property int index

                objectName: modelData.objectName || ""
                readonly property bool current: modelData.value === root.currentValue
                // `.seg:has(input:checked)`: the chosen option takes more room
                // than the others. It does so by padding, not by scaling or
                // dimming: a scaled native-rendered label blurs, and a dimmed
                // one was hard to read (owner, 2026-10-21).
                readonly property bool resting: root.hasSelection && !option.current

                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: root.compact ? 1 : -1
                Layout.minimumWidth: 0
                text: modelData.label || ""
                checked: current
                Keys.onLeftPressed: root.selectNeighbor(index, -1)
                Keys.onRightPressed: root.selectNeighbor(index, 1)
                Keys.onReturnPressed: event => { if (!event.isAutoRepeat) option.click() }
                Keys.onEnterPressed: event => { if (!event.isAutoRepeat) option.click() }
                focusPolicy: Qt.TabFocus
                hoverEnabled: true
                leftPadding: root.optionPadding + option.paddingDelta
                rightPadding: root.optionPadding + option.paddingDelta
                // Not animated: the plate glides to the option's final box, and a
                // box that kept changing would restart the glide every frame.
                readonly property real paddingDelta: root.compact ? 0 : (option.current ? 3 : (option.resting ? -2 : 0))
                property real visualScale: Theme.motion && option.down ? 0.96 : 1.0

                Behavior on visualScale { enabled: option.feedbackVisible && Theme.motion; SmoothedAnimation { id: pressMotion; velocity: -1; duration: option.feedbackVisible ? Theme.motionMedium : 0; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard } }

                // The plate is root's selectionPlate, shared by all options. The option draws only
                // its keyboard ring: Space and the arrows change the theme or the language, so the
                // focused option must show (review 2026-12-16).
                background: Rectangle {
                    objectName: "segmentFocusRing"
                    color: "transparent"
                    radius: Theme.radiusS
                    border.width: 2
                    border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
                    visible: option.visualFocus
                }
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checkable: true
                Accessible.checked: option.current

                // Share of this option under the gliding plate (0-1).
                readonly property real covered: selectionPlate.cover(optionRow.x + option.x, option.width)
                readonly property color restInk: option.hovered ? Theme.textPrimary : Theme.textSecondary
                readonly property color chosenInk: Theme.eorzea ? Theme.tabActiveText : Theme.accent
                readonly property color ink: Theme.blend(option.restInk, option.chosenInk, option.covered)

                contentItem: Item {
                    // The label's natural width, not the width it is cut to: the option asks for
                    // the room its whole label needs.
                    implicitWidth: optionLabel.implicitWidth + (option.modelData.icon ? 18 : 0)
                    implicitHeight: optionFace.implicitHeight
                    scale: option.visualScale

                    Row {
                        id: optionFace
                        anchors.centerIn: parent
                        spacing: 5

                        Image {
                            visible: !!option.modelData.icon
                            width: 13
                            height: 13
                            anchors.verticalCenter: parent.verticalCenter
                            source: option.modelData.icon ? Lucide.source(option.modelData.icon, option.ink) : ""
                            sourceSize: Qt.size(26, 26)
                        }
                        Text {
                            id: optionLabel
                            objectName: option.objectName ? option.objectName + "Label" : ""
                            wrapMode: root.compact ? Text.WordWrap : Text.NoWrap
                            textFormat: Text.PlainText
                            text: option.text
                            // A control narrower than its options (a long translation): the label is cut, never drawn over its neighbour.
                            width: Math.min(implicitWidth, Math.max(0, option.availableWidth - (option.modelData.icon ? 18 : 0)))
                            elide: root.compact ? Text.ElideNone : Text.ElideRight
                            ElideTip {}
                            color: option.ink
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            // An option may name its own face (the language card draws
                            // 繁體中文 / 日本語 in their own shapes); the rest keep the body font.
                            font.family: option.modelData.family || Theme.bodyFamily
                            font.pixelSize: root.compact ? Theme.fs(11) : (Theme.eorzea ? 12 : 13)
                            font.weight: option.current
                                         ? (Theme.eorzea ? Font.Bold : Font.DemiBold)
                                         : Font.Normal
                        }
                    }
                }

                onClicked: {
                    root.activatedOption = option
                    root.activated(modelData.value)
                }
            }
        }
    }
}
