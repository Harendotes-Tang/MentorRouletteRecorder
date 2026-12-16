import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

// One entry of the sidebar navigation: `.navi` / `.navi[data-active]`.
// The first column carries the page's Lucide icon (`iconName`), or the
// prototype's two-digit number when a caller passes one; the settings page's
// sub-navigation (`.navi.set-navi`) uses neither and adds a `sub` line.
// Classic (workbench.css) draws the current page as an accent-100 plate with
// accent text at 600; eorzea as a gold gradient plate with a 2 px gold bar down
// its left edge.
Button {
    id: navItem
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)

    Translate { id: contentShift; x: navItem.visualShift }


    property string number: ""
    property string iconName: ""
    property string label: ""
    // JhengHei's native rasterizer can drop 一 at fractional DPI (e.g. 150%).
    // Draw Traditional Chinese navigation text from its outlines instead.
    readonly property int labelRenderType: Theme.bodyRenderType
    readonly property bool hasIcon: iconName.length > 0 && Lucide.has(iconName)
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    property string sub: ""
    property bool current: false
    /// The owner draws the current page's plate itself (the main sidebar slides
    /// one plate between its entries); this entry then only colours its text.
    property bool plateExternal: false
    readonly property bool plated: current && !plateExternal
    // The hover plate; at rest the background holds it at zero alpha.
    readonly property color hoverColor: Theme.fill

    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    // Named, described and marked current for a screen reader; the ring below shows a
    // keyboard user where Space lands (review 2026-12-16).
    text: navItem.label
    Accessible.description: navItem.sub
    Accessible.checkable: true
    Accessible.checked: navItem.current
    padding: 0
    implicitHeight: sub.length > 0
                    ? labelColumn.implicitHeight + 18
                    : (Theme.eorzea ? 34 : 40)

    // Hover eases the icon and label 3 px right (visualShift below); `.navi:active`
    // scales to .97 and drops the hover shift. Both stay put under reduced motion.
    // Only painted layers move; pointer and keyboard targets remain stationary.
    property real visualScale: Theme.motion && navItem.down ? 0.97 : 1.0
    // Hover (2026-11-19, owner: the old one did not feel right): the plate fades
    // in where it is instead of appearing at once and nudging sideways with the
    // text; only the icon and label ease 3 px to the right. The current page
    // keeps still: it already has its own plate.
    property real visualShift: Theme.motion && navItem.hovered && !navItem.down && !navItem.current ? 3 : 0
    property real hoverLevel: navItem.hovered && !navItem.current ? 1 : 0
    Behavior on hoverLevel { enabled: navItem.feedbackVisible && Theme.motion
        NumberAnimation { duration: navItem.hovered ? 140 : 220; easing.type: Easing.OutCubic }
    }
    Behavior on visualScale { enabled: navItem.feedbackVisible && Theme.motion;
        SmoothedAnimation { id: pressMotion; velocity: -1; duration: navItem.feedbackVisible ? Theme.motionControl : 0 }
    }
    Behavior on visualShift { enabled: navItem.feedbackVisible && Theme.motion
        NumberAnimation { id: hoverShiftMotion; duration: navItem.feedbackVisible ? Theme.motionControl : 0; easing.type: Easing.OutCubic }
    }
    background: Rectangle {
        readonly property color hoverFill: Theme.eorzea ? Theme.fill : navItem.hoverColor
        scale: navItem.visualScale
        radius: Theme.radiusS
        color: navItem.plated && !Theme.eorzea
               ? Theme.accentMuted
               : Qt.rgba(hoverFill.r, hoverFill.g, hoverFill.b, hoverFill.a * navItem.hoverLevel)


        // .navi[data-active] gradient plate
        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            visible: Theme.eorzea && opacity > 0
            opacity: navItem.plated ? 1 : 0
            Behavior on opacity { enabled: navItem.feedbackVisible && Theme.motion; SmoothedAnimation { velocity: -1; id: activePlateMotion; duration: navItem.feedbackVisible ? Theme.motionMedium : 0 } }
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: Theme.navActiveStart }
                GradientStop { position: 1.0; color: Theme.navActiveEnd }
            }
        }

        Rectangle {
            objectName: "navItemFocusRing"
            anchors.fill: parent
            radius: parent.radius
            color: "transparent"
            border.width: 2
            border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
            visible: navItem.visualFocus
        }

        // the 2 px gold bar with its soft glow
        Rectangle {
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.topMargin: 4
            anchors.bottomMargin: 4
            width: 2
            visible: Theme.eorzea && navItem.plated
            color: Theme.gold2

            Rectangle {
                anchors.centerIn: parent
                width: 6
                height: parent.height + 4
                color: Theme.gold
                opacity: 0.28
            }
        }
    }

    contentItem: RowLayout {
        scale: navItem.visualScale
        transform: contentShift
        anchors.fill: parent
        anchors.leftMargin: Theme.eorzea ? 10 : 12
        anchors.rightMargin: 12
        spacing: 10

        // Drawn in the label's colour, so the current page's icon is accent
        // (classic) or heading gold (eorzea) like its text.
        Image {
            id: icon
            objectName: "navIcon"
            visible: navItem.hasIcon
            Layout.preferredWidth: 16
            Layout.preferredHeight: 16
            Layout.alignment: Qt.AlignVCenter
            sourceSize: Qt.size(Math.round(16 * navItem.pixelRatio), Math.round(16 * navItem.pixelRatio))
            source: navItem.hasIcon ? Lucide.source(navItem.iconName, labelText.color) : ""
            fillMode: Image.PreserveAspectFit
            smooth: true
        }

        Text {
            objectName: "navNumber"
            visible: navItem.number.length > 0 && !navItem.hasIcon
            textFormat: Text.PlainText
            text: navItem.number
            // Classic: the number column is set in the mono face, t4, text-3. Eorzea quiets
            // the other pages' numbers by colour, never by fading them (ui-design §6.4).
            color: Theme.eorzea
                   ? (navItem.current ? Theme.headingColor
                                      : Theme.textMuted)
                   : Theme.textMuted
            font.family: Theme.eorzea ? Theme.headingFamily : Theme.plexMonoFamily
            font.pixelSize: Theme.eorzea ? 10 : 13
            font.weight: Theme.eorzea && navItem.current ? Font.Bold
                         : (Theme.eorzea ? Font.Normal : Font.Medium)
            font.features: ({ "tnum": 1 })
        }

        ColumnLayout {
            id: labelColumn

            Layout.fillWidth: true
            spacing: 1

            Text {
                id: labelText

                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: navItem.label
                color: Theme.eorzea
                       ? (navItem.current ? Theme.headingColor
                                          : (navItem.hovered ? Theme.textPrimary
                                                             : Theme.textSecondary))
                       : (navItem.current ? Theme.accent
                                          : (navItem.hovered ? Theme.textPrimary : Theme.textSecondary))
                // Classic: t2 (15 px); 500 at rest, 600 on the current page.
                renderType: navItem.labelRenderType
                font.family: Theme.bodyFamily
                font.pixelSize: Theme.eorzea ? 13 : 15
                font.weight: Theme.eorzea
                             ? (navItem.current ? Font.Bold : Font.Normal)
                             : (navItem.current ? Font.DemiBold : Font.Medium)
                elide: Text.ElideRight
                ElideTip {}
            }

            // `.set-navi-sub`: text-2 at rest; on the current entry it takes the
            // label's colour at .8. A translation longer than the 168 px column
            // takes a second line instead of losing its last item.
            Text {
                Layout.fillWidth: true
                visible: navItem.sub.length > 0
                textFormat: Text.PlainText
                text: navItem.sub
                color: navItem.current ? labelText.color : Theme.textSecondary
                opacity: navItem.current ? 0.8 : 1.0
                renderType: navItem.labelRenderType
                font.family: Theme.bodyFamily
                font.pixelSize: 11
                font.weight: Font.Normal
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
                ElideTip {}
            }
        }
    }
}
