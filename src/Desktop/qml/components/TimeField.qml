pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// Time-of-day entry: typed digits (2130, 21:30, 9:5) are written as HH:mm, or
// the hour and minute are picked behind the clock icon. `text` stays the plain
// string the run form validates (HH:mm, HH:mm:ss or HH:mm:ss.zzz).
StyledTextField {
    id: field

    /// True when the text is empty or a time the run form accepts.
    readonly property bool valid: text.trim().length === 0 || field.parse(text) !== null
    readonly property alias pickerOpen: popup.visible
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1

    placeholderText: qsTr("时:分")
    leftPadding: 8
    rightPadding: 28
    inputMethodHints: Qt.ImhPreferNumbers
    color: field.valid ? Theme.textPrimary : Theme.red

    /// "H:m", "HH:mm", "HH:mm:ss" or "HH:mm:ss.zzz" -> {hour, minute, second, msec}, else null.
    function parse(value) {
        const match = /^(\d{1,2}):(\d{1,2})(?::(\d{1,2})(?:\.(\d{1,3}))?)?$/.exec(value.trim())
        if (!match)
            return null
        const hour = Number(match[1]), minute = Number(match[2])
        const second = match[3] === undefined ? 0 : Number(match[3])
        if (hour > 23 || minute > 59 || second > 59)
            return null
        return { hour: hour, minute: minute, second: second,
                 msec: match[4] === undefined ? 0 : Number(match[4].padEnd(3, "0")) }
    }

    function pad(number) {
        return (number < 10 ? "0" : "") + number
    }

    /// Bare digits are punctuated as they are typed: 21 -> 21:, 2130 -> 21:30,
    /// 930 -> 09:30, 213045 -> 21:30:45; an already punctuated 21:3045 gains its
    /// second colon. Other text containing a colon is left alone.
    function completeDigits() {
        const raw = field.text.trim()
        const seconds = /^(\d{2}):(\d{2})(\d{1,2})$/.exec(raw)
        if (seconds) {
            field.text = seconds[1] + ":" + seconds[2] + ":" + seconds[3]
            field.cursorPosition = field.text.length
            return
        }
        if (!/^\d+$/.test(raw))
            return
        let next = raw
        if (raw.length === 2 && Number(raw) <= 23)
            next = raw + ":"
        else if (raw.length === 3)
            next = "0" + raw[0] + ":" + raw.substr(1)
        else if (raw.length === 4)
            next = raw.substr(0, 2) + ":" + raw.substr(2)
        else if (raw.length === 6)
            next = raw.substr(0, 2) + ":" + raw.substr(2, 2) + ":" + raw.substr(4)
        if (next !== raw) {
            field.text = next
            field.cursorPosition = next.length
        }
    }

    /// 9:5 -> 09:05 once the user leaves the field; invalid text stays as typed (and red).
    function canonicalize() {
        const parsed = field.parse(field.text)
        if (!parsed)
            return
        const seconds = parsed.second > 0 || parsed.msec > 0 ? ":" + pad(parsed.second) : ""
        const msec = parsed.msec > 0 ? "." + String(parsed.msec).padStart(3, "0") : ""
        field.text = pad(parsed.hour) + ":" + pad(parsed.minute) + seconds + msec
    }

    /// The wheels pick an hour and a minute only: confirming the ones already
    /// in the field keeps its seconds, so 确定 without moving them is no edit
    /// (audit 2026-11-03 L1-7).
    function select(hour, minute) {
        const shown = field.parse(field.text)
        if (!shown || shown.hour !== hour || shown.minute !== minute)
            field.text = pad(hour) + ":" + pad(minute)
        popup.close()
    }

    /// Now as { hour, minute, second } in the 显示时区 (Fmt; the system's without it).
    function nowParts() {
        const text = typeof Runtime.fmt !== "undefined" && Runtime.fmt ? Runtime.fmt.nowLocalTime() : ""
        const parsed = text ? field.parse(text) : null
        if (parsed)
            return parsed
        const now = new Date()
        return { hour: now.getHours(), minute: now.getMinutes(), second: now.getSeconds() }
    }

    function selectNow() {
        const now = field.nowParts()
        field.text = pad(now.hour) + ":" + pad(now.minute) + ":" + pad(now.second)
        popup.close()
    }

    function openPicker() {
        const parsed = field.parse(field.text)
        const now = field.nowParts()
        hourWheel.currentIndex = parsed ? parsed.hour : now.hour
        minuteWheel.currentIndex = parsed ? parsed.minute : now.minute
        popup.open()
    }

    /// The text's length after its last change, typed or set. textEdited is
    /// emitted before textChanged, so while an edit is handled this is still the
    /// length before it: only an edit that made the text longer is punctuated,
    /// and a Backspace over the colon completeDigits() added stays done (review L1-8).
    property int settledLength: 0
    Component.onCompleted: settledLength = text.length
    onTextChanged: settledLength = text.length
    onTextEdited: {
        if (text.length > settledLength)
            completeDigits()
    }
    onEditingFinished: canonicalize()

    Image {
        id: clockIcon
        objectName: "clockIcon"
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: 14
        height: 14
        sourceSize: Qt.size(Math.round(14 * field.pixelRatio), Math.round(14 * field.pixelRatio))
        source: Lucide.source("clock", clockHover.hovered || field.pickerShowing ? Theme.textPrimary : Theme.textSecondary)
        fillMode: Image.PreserveAspectFit
        smooth: true

        HoverHandler { id: clockHover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: field.pickerShowing ? popup.close() : field.openPicker() }
    }
    // Open until it starts to leave: a picker in its exit is still visible but disabled
    // (motion/MotionDropdownExit), and a tap then opens it again instead of being lost.
    readonly property bool pickerShowing: popup.visible && popup.enabled

    Popup {
        id: popup
        objectName: "timePopup"
        y: placement.above ? -height - placement.gap : field.height + placement.gap
        property PopupPlacement placement: PopupPlacement { id: placement; anchor: field; popup: popup }
        onAboutToShow: placement.place(implicitHeight)
        padding: 8
        // Esc closes only the picker when it holds the focus, not a dialog around the field
        // (audit 2026-11-10 L1-1), as DateField's calendar does.
        focus: true
        modal: false
        dim: false
        // UI Moments 08, card 32, as DateField's calendar: grows out of the field's edge
        // (below it, left edges aligned) while fading in, shrinks back while fading out,
        // disabled during the exit; `enabled` stays unbound. The wheels are not a list:
        // no row reveal.
        transformOrigin: placement.above ? Popup.BottomLeft : Popup.TopLeft
        enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }
        exit: MotionDropdownExit { animated: Theme.motion; duration: Theme.motionControl }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        // As it starts to show, not once the entrance has played: see DateField.
        onVisibleChanged: if (visible) hourWheel.forceActiveFocus()
        // As it starts to leave, not once the exit has played: see DateField.
        onAboutToHide: field.forceActiveFocus()

        background: Rectangle {
            radius: Theme.radiusS
            color: Theme.surface
            border.width: 1
            border.color: Theme.border
        }

        contentItem: Column {
            spacing: 6

            Row {
                spacing: 2

                component Wheel: Tumbler {
                    id: wheel
                    width: 44
                    height: 120
                    visibleItemCount: 5
                    wrap: true
                    // The values are not faded towards the edges, so the wheel cuts them there.
                    clip: true
                    // Accumulate high-resolution wheel deltas; a partial notch
                    // must not jump a whole hour/minute on every event.
                    property real wheelRemainder: 0
                    function scrollBy(delta) {
                        wheelRemainder += delta
                        const steps = Math.trunc(wheelRemainder / 120)
                        if (steps === 0)
                            return
                        wheelRemainder -= steps * 120
                        currentIndex = ((currentIndex - steps) % count + count) % count
                    }
                    MouseArea {
                        anchors.fill: parent
                        acceptedButtons: Qt.NoButton
                        onWheel: function(event) {
                            wheel.scrollBy(event.angleDelta.y)
                            event.accepted = true
                        }
                    }
                    delegate: Text {
                        id: numberLabel
                        required property var modelData
                        required property int index
                        objectName: wheel.objectName + "Value" + index
                        textFormat: Text.PlainText
                        text: field.pad(modelData)
                        // The value under the bar is the one picked; the others are quieter
                        // the further they lie from it, by colour, never faded (ui-design §6.4).
                        color: Math.abs(Tumbler.displacement) < 0.5 ? Theme.textPrimary
                             : Math.abs(Tumbler.displacement) < 1.5 ? Theme.textSecondary : Theme.textMuted
                        font.pixelSize: Theme.fs(index === wheel.currentIndex ? 15 : 12)
                        font.weight: index === wheel.currentIndex ? Font.DemiBold : Font.Normal
                        font.family: Theme.figureFamily
                        font.features: ({ "tnum": 1 })
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        TapHandler {
                            // DragThreshold yields to the Tumbler's flick gesture.
                            gesturePolicy: TapHandler.DragThreshold
                            onTapped: wheel.currentIndex = numberLabel.index
                        }
                    }
                }

                Wheel { id: hourWheel; objectName: "hourWheel"; model: 24 }
                Text {
                    height: 120
                    text: ":"
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(15)
                    verticalAlignment: Text.AlignVCenter
                }
                Wheel { id: minuteWheel; objectName: "minuteWheel"; model: 60 }
            }

            Row {
                spacing: 6
                AppButton {
                    objectName: "timeNowButton"
                    compact: true
                    variant: "ghost"
                    text: qsTr("现在")
                    onClicked: field.selectNow()
                }
                AppButton {
                    objectName: "timePickButton"
                    compact: true
                    variant: "primary"
                    text: qsTr("确定")
                    onClicked: field.select(hourWheel.currentIndex, minuteWheel.currentIndex)
                }
            }
        }
    }
}
