import QtQuick

// The plate behind the current row of a list: it fades in on the row that becomes
// current while the previous row's plate fades out, each in its own place.
// Put one behind every row.
//   MotionRowHighlight { anchors.fill: parent; active: row.isCurrent; color: "#3a3a48"; radius: 6 }
// Reproduces UI Moments Issue 08, card 32 "Dropdown": choosing another row does
// NOT slide one plate between the rows - for about 200 ms both rows carry a plate,
// the old one fading while the new one comes in. (A plate that travels and
// stretches belongs to card 02 "Day Picker": MotionSelectionSlide.)
Rectangle {
    id: root

    property bool active: false
    property bool animated: true
    property int duration: 200
    // 0 = no plate, 1 = full plate.
    property real level: active ? 1 : 0
    readonly property bool fading: fade.running

    opacity: level
    visible: level > 0

    Behavior on level {
        enabled: root.animated
        NumberAnimation { id: fade; duration: root.duration; easing.type: Easing.OutCubic }
    }
}
