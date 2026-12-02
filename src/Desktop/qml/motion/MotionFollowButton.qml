pragma ComponentBehavior: Bound

import QtQuick

// Follow / Following: a stack of follower avatars with the viewer's own
// avatar turning in at its end (or out of it), and a pill button whose colour
// and width ease to the new state while its label rolls one line and the tick
// is drawn in. Reproduces UI Moments Issue 08, card 30 "Follow".
//
//   MotionFollowButton { following: profile.followed; onToggled: f => api.follow(f) }
//
// The card's follower count ("12.5k" -> "12.4k") is the host's
// MotionRollingNumber bound to its own figure; this component exposes
// `following` and `switching` for it. Clicking the pill flips `following`
// and emits toggled(following).
//
// Departure from the card: the video cross-fades the whole pill, label
// included; here the label rolls instead (MotionKit never fades text that is
// read in place).
Item {
    id: root

    property bool following: false
    property string followText: "Follow"
    property string followingText: "Following"
    property bool interactive: true
    property alias font: fontProbe.font

    property color accentColor: "#e9a8dc"        // "Follow" pill
    property color accentTextColor: "#2a1f28"
    property color followingColor: "#3a3b41"     // "Following" pill
    property color followingTextColor: "#f2f2f4"

    // Avatars already in the stack, left to right, and the viewer's own.
    property bool showAvatars: true
    property var avatarColors: ["#5c5d63", "#86878d", "#6e6f75"]
    property color selfColor: "#f0f0f2"
    property color avatarRing: "#1d1e23"
    property real avatarSize: 18
    property real avatarOverlap: 6
    property real gap: 10

    property real pillHeight: 24
    property real pillPadding: 12

    property bool animated: true
    property int duration: 260
    property int rollDuration: 280

    signal toggled(bool following)

    // 0 = Follow, 1 = Following; colour, width, tick and own avatar follow it.
    property real grade: following ? 1 : 0
    property real roll: 1                 // 0 -> 1 while the label rolls
    property string previousLabel: ""
    readonly property string label: following ? followingText : followText
    readonly property bool switching: gradeMotion.running || rollMotion.running

    implicitWidth: stack.width + gap + pill.width
    implicitHeight: Math.max(pillHeight, avatarSize)

    Behavior on grade {
        enabled: root.animated
        NumberAnimation { id: gradeMotion; duration: root.duration; easing.type: Easing.OutCubic }
    }

    onFollowingChanged: {
        previousLabel = following ? followText : followingText
        if (!animated) { rollMotion.stop(); roll = 1; return }
        rollMotion.restart()
    }
    onAnimatedChanged: if (!animated) { rollMotion.stop(); roll = 1 }

    NumberAnimation {
        id: rollMotion
        target: root; property: "roll"; from: 0; to: 1
        duration: root.rollDuration
        easing.type: Easing.OutCubic
        onStopped: root.roll = 1
    }

    Text { id: fontProbe; visible: false; font.pixelSize: 11; font.bold: true }
    TextMetrics { id: followMetrics; font: fontProbe.font; text: root.followText }
    TextMetrics { id: followingMetrics; font: fontProbe.font; text: root.followingText }

    Item {
        id: stack
        visible: root.showAvatars
        readonly property real step: root.avatarSize - root.avatarOverlap
        // The own avatar's slot opens with it.
        width: !root.showAvatars ? 0
            : root.avatarColors.length * step + root.avatarOverlap + step * root.grade
        height: root.avatarSize
        anchors.verticalCenter: parent.verticalCenter

        Repeater {
            model: root.avatarColors.length
            delegate: Rectangle {
                required property int index
                x: index * stack.step
                width: root.avatarSize; height: width; radius: width / 2
                color: root.avatarColors[index]
                border.color: root.avatarRing
                border.width: 1.5
            }
        }
        // The viewer's avatar turns in edge-on around its upright axis.
        Rectangle {
            id: own
            x: root.avatarColors.length * stack.step
            width: root.avatarSize; height: width; radius: width / 2
            color: root.selfColor
            border.color: root.avatarRing
            border.width: 1.5
            visible: root.grade > 0.02
            transform: Rotation {
                origin.x: own.width / 2
                axis { x: 0; y: 1; z: 0 }
                angle: (1 - root.grade) * 90
            }
        }
    }

    Rectangle {
        id: pill
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        readonly property real tickRoom: root.pillHeight * 0.5
        readonly property real followWidth: followMetrics.advanceWidth + 2 * root.pillPadding
        readonly property real followingWidth: followingMetrics.advanceWidth + 2 * root.pillPadding + tickRoom
        width: followWidth + (followingWidth - followWidth) * root.grade
        height: root.pillHeight
        radius: height / 2
        color: Qt.rgba(root.accentColor.r + (root.followingColor.r - root.accentColor.r) * root.grade,
                       root.accentColor.g + (root.followingColor.g - root.accentColor.g) * root.grade,
                       root.accentColor.b + (root.followingColor.b - root.accentColor.b) * root.grade, 1)
        clip: true

        // Label line: the new label rolls up from below, the old one leaves upward.
        Item {
            id: line
            anchors.fill: parent
            readonly property color ink: root.following ? root.followingTextColor : root.accentTextColor
            readonly property color oldInk: root.following ? root.accentTextColor : root.followingTextColor

            Item {
                width: parent.width; height: parent.height
                y: (1 - root.roll) * parent.height
                Row {
                    anchors.centerIn: parent
                    spacing: 4
                    // Tick: short leg then long leg, drawn as the label settles.
                    Item {
                        visible: root.following
                        width: pill.tickRoom * 0.75; height: pill.tickRoom * 0.75
                        anchors.verticalCenter: parent.verticalCenter
                        readonly property real draw: root.animated ? Math.max(0, Math.min(1, root.roll * 1.4 - 0.2)) : 1
                        Rectangle {
                            x: parent.width * 0.08; y: parent.height * 0.52
                            width: parent.width * 0.38 * Math.min(1, parent.draw * 2.2); height: 1.8; radius: 1
                            transformOrigin: Item.Left; rotation: 45; antialiasing: true
                            color: line.ink
                        }
                        Rectangle {
                            x: parent.width * 0.35; y: parent.height * 0.79
                            width: parent.width * 0.78 * Math.max(0, parent.draw * 2.2 - 1.2) / 1.0; height: 1.8; radius: 1
                            transformOrigin: Item.Left; rotation: -50; antialiasing: true
                            color: line.ink
                            visible: width > 0
                        }
                    }
                    Text {
                        text: root.label
                        textFormat: Text.PlainText
                        font: fontProbe.font
                        color: line.ink
                    }
                }
            }
            Text {
                visible: root.roll < 1
                anchors.horizontalCenter: parent.horizontalCenter
                y: (parent.height - height) / 2 - root.roll * parent.height
                text: root.previousLabel
                textFormat: Text.PlainText
                font: fontProbe.font
                color: line.oldInk
            }
        }

        MouseArea {
            anchors.fill: parent
            enabled: root.interactive
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                root.following = !root.following
                root.toggled(root.following)
            }
        }
    }
}
