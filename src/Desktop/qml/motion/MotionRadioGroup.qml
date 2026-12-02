pragma ComponentBehavior: Bound

import QtQuick

// A list of radio rows. Choosing a row shrinks the old dot away while the new
// one grows in its ring, the selected row's outline passes from the old row
// to the new one (cross-fade, as the card shows; `slideOutline: true` moves a
// single outline instead), and an optional total line under the rows rolls to
// its new figure (MotionRollingNumber). Reproduces UI Moments Issue 08,
// card 27 "Radio".
//
//   MotionRadioGroup {
//       width: 220
//       model: [{ label: "Standard", detail: "Free" }, { label: "Express", detail: "$9" }]
//       totalLabel: "Total"; totalText: "$" + total.toFixed(2)
//       onActivated: index => shipping = index
//   }
//
// Clicking a row sets currentIndex and emits activated(index); a host may
// also drive currentIndex itself.
Item {
    id: root

    // Each entry: { label, detail } (detail optional).
    property var model: []
    property int currentIndex: 0
    property bool interactive: true
    property alias font: fontProbe.font
    property real rowHeight: 30
    property real rowSpacing: 7
    property real rowRadius: 9
    property real ringSize: 13

    property color accentColor: "#b9a2f0"
    property color rowColor: "#26272c"
    property color outlineColor: "#c9bdf2"
    property color ringColor: "#5a5b63"
    property color textColor: "#f0f0f3"
    property color detailColor: "#8a8b93"
    property real outlineWidth: 1.5

    // Total line under the rows; hidden while totalText is empty.
    property string totalLabel: ""
    property string totalText: ""
    property color totalColor: "#f4f4f6"
    property color totalLabelColor: "#8a8b93"
    property real totalGap: 10

    property bool animated: true
    property int duration: 220
    property int rollDuration: 380
    property bool slideOutline: false

    signal activated(int index)

    readonly property real rowsHeight: model.length > 0
        ? model.length * rowHeight + (model.length - 1) * rowSpacing : 0
    implicitWidth: 220
    implicitHeight: rowsHeight + (totalText !== "" ? totalGap + total.implicitHeight : 0)

    Text { id: fontProbe; visible: false; font.pixelSize: 11; font.bold: true }

    // Single moving outline (slideOutline only).
    Rectangle {
        id: slidingOutline
        visible: root.slideOutline && root.currentIndex >= 0 && root.currentIndex < root.model.length
        z: 2
        width: root.width
        height: root.rowHeight
        radius: root.rowRadius
        color: "transparent"
        border.color: root.outlineColor
        border.width: root.outlineWidth
        y: root.currentIndex * (root.rowHeight + root.rowSpacing)
        Behavior on y {
            enabled: root.animated
            NumberAnimation { duration: root.duration + 60; easing.type: Easing.OutCubic }
        }
    }

    Repeater {
        model: root.model.length
        delegate: Item {
            id: row
            required property int index
            readonly property var entry: root.model[index] || ({})
            readonly property bool chosen: index === root.currentIndex
            // 0 = idle, 1 = chosen; every chosen-dependent visual follows it.
            property real grade: chosen ? 1 : 0
            Behavior on grade {
                enabled: root.animated
                NumberAnimation { duration: root.duration; easing.type: Easing.OutCubic }
            }

            y: index * (root.rowHeight + root.rowSpacing)
            width: root.width
            height: root.rowHeight

            Rectangle {
                anchors.fill: parent
                radius: root.rowRadius
                color: root.rowColor
            }
            Rectangle {
                anchors.fill: parent
                visible: !root.slideOutline && row.grade > 0.01
                radius: root.rowRadius
                color: "transparent"
                border.color: root.outlineColor
                border.width: root.outlineWidth
                opacity: row.grade
            }
            // Ring, tinted toward the accent; the dot grows from the centre.
            Rectangle {
                id: ring
                x: 10
                anchors.verticalCenter: parent.verticalCenter
                width: root.ringSize; height: width; radius: width / 2
                color: "transparent"
                border.width: 1.5
                border.color: Qt.tint(root.ringColor, Qt.rgba(root.accentColor.r, root.accentColor.g, root.accentColor.b, row.grade))
                Rectangle {
                    anchors.centerIn: parent
                    readonly property real full: ring.width - 6
                    width: full * row.grade; height: width; radius: width / 2
                    visible: row.grade > 0.02
                    color: root.accentColor
                }
            }
            Text {
                anchors.left: ring.right
                anchors.leftMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                text: row.entry.label || ""
                textFormat: Text.PlainText
                font: fontProbe.font
                color: root.textColor
            }
            Text {
                anchors.right: parent.right
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                text: row.entry.detail || ""
                textFormat: Text.PlainText
                font.pixelSize: Math.max(8, fontProbe.font.pixelSize - 2)
                font.family: fontProbe.font.family
                color: root.detailColor
            }
            MouseArea {
                anchors.fill: parent
                enabled: root.interactive
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (root.currentIndex !== row.index) {
                        root.currentIndex = row.index
                        root.activated(row.index)
                    }
                }
            }
        }
    }

    Item {
        visible: root.totalText !== ""
        y: root.rowsHeight + root.totalGap
        width: root.width
        height: total.implicitHeight
        Text {
            x: 4
            anchors.verticalCenter: parent.verticalCenter
            text: root.totalLabel
            textFormat: Text.PlainText
            font.pixelSize: Math.max(8, fontProbe.font.pixelSize - 2)
            font.family: fontProbe.font.family
            color: root.totalLabelColor
        }
        MotionRollingNumber {
            id: total
            anchors.right: parent.right
            anchors.rightMargin: 4
            width: implicitWidth
            text: root.totalText
            font.pixelSize: fontProbe.font.pixelSize
            font.family: fontProbe.font.family
            font.bold: true
            color: root.totalColor
            animated: root.animated
            duration: root.rollDuration
        }
    }
}
