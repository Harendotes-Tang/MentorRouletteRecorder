import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// Sample the delay only when the row changes direction. Scrolling a virtual
// list back to an existing match must not replay its entrance.
ItemDelegate {
    id: hint
    required property bool live
    required property SuggestionPopup panel
    required property var delayForRow
    property bool animateEntry: true
    readonly property real fullHeight: Math.max(panel.rowHeight, label.implicitHeight + 6)
    signal pruneRequested()
    font.pixelSize: Theme.fs(13)
    // 0 = closed, 1 = open; the text rises into the row as it opens.
    property real openness: 0
    property real rise: 1
    height: fullHeight * openness
    visible: openness > 0
    clip: true
    topPadding: 0
    bottomPadding: 0
    enabled: live
    focusPolicy: Qt.NoFocus
    Accessible.name: text
    function settle(created) {
        motion.stop()
        if (!Theme.motion || (created && live && !animateEntry)) {
            openness = live ? 1 : 0
            rise = live ? 0 : 1
            if (!live) pruneRequested()
            return
        }
        wait.duration = Math.round(delayForRow())
        motion.restart()
    }
    Component.onCompleted: settle(true)
    onLiveChanged: settle(false)
    SequentialAnimation {
        id: motion
        PauseAnimation { id: wait }
        ParallelAnimation {
            NumberAnimation {
                target: hint; property: "openness"; to: hint.live ? 1 : 0
                duration: hint.panel.openDuration; easing.type: Easing.OutCubic
            }
            NumberAnimation {
                target: hint; property: "rise"; to: hint.live ? 0 : 1
                duration: hint.live ? hint.panel.openDuration * 1.2 : hint.panel.openDuration
                easing.type: Easing.OutCubic
            }
        }
        onFinished: if (!hint.live) hint.pruneRequested()
    }
    background: Rectangle {
        radius: Theme.radiusXs
        color: hint.hovered || hint.highlighted ? Theme.fill : "transparent"
    }
    contentItem: Item {
        Text {
            id: label
            renderType: Theme.bodyRenderType
            width: parent.width
            height: hint.fullHeight
            y: hint.panel.rowHeight * 0.6 * hint.rise
            text: hint.text
            textFormat: Text.PlainText
            color: Theme.textPrimary
            font: hint.font
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
        }
    }
}
