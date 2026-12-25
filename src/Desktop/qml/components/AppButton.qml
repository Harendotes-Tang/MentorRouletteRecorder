pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0
import "Lucide.js" as Lucide
import "OverlayIcons.js" as OverlayIcons

// Shared button for `.btn` / `.btn-primary` / `.btn-secondary` / `.btn-ghost`.
// In the game themes a filled accent plate means "selected" (SegmentedControl, the
// wizard's cards and chips), so a primary button must not rest on one: next to a
// secondary button it read as the chosen half of a toggle, and 通关 in the result
// question as an answer already given. It rests as a tinted plate (accent at low alpha)
// in a bright accent frame - heavier than a secondary button, which in harendotes is an
// accent outline itself - and takes the solid plate only under the pointer or while pressed.
// Classic (workbench.css): secondary is a surface button with a neutral-300
// frame, primary a solid accent with 600 text, ghost accent text on nothing;
// disabled is a fill plate with muted text rather than a faded button.
Button {
    id: control
    readonly property bool feedbackVisible: visible && (!Window.window || Window.window.visible)
    // A busy icon (iconSpinning) keeps the button's busy look until the turn it is in has ended,
    // and for at least 600 ms: a refresh answered from a cache within a frame still greys the
    // button and turns its icon, so the click is seen to work (owner, 2026-12-08). The icon it
    // turned stays until then, so a tick standing for the result comes after the turn, and
    // clicks and keys do nothing meanwhile.
    readonly property bool busyShown: iconSpinning || busyFloor.running || iconSpin.settling
    // Enabled and not holding that busy look: what the colours follow.
    readonly property bool live: enabled && !busyShown
    property string heldIconName: ""
    readonly property string shownIconName: busyShown && heldIconName.length > 0 ? heldIconName : iconName
    onIconSpinningChanged: {
        if (!iconSpinning)
            return
        // The tick of an earlier result is not the icon that turns.
        if (iconName !== "check")
            heldIconName = iconName
        // Work begun while the button is out of sight (a refresh behind a closed panel) has
        // nothing to show: a later click on it is not held back.
        if (feedbackVisible)
            busyFloor.restart()
    }
    Timer { id: busyFloor; interval: 600 }
    Keys.onPressed: event => {
        if (control.busyShown && [Qt.Key_Space, Qt.Key_Return, Qt.Key_Enter, Qt.Key_Select].includes(event.key))
            event.accepted = true
    }
    Keys.onReleased: event => {
        if (control.busyShown && [Qt.Key_Space, Qt.Key_Return, Qt.Key_Enter, Qt.Key_Select].includes(event.key))
            event.accepted = true
    }


    property string variant: "secondary"
    // The small 11 px variant used in the title bar and inside panels.
    property bool compact: false
    // A Lucide icon (components/Lucide.js) drawn before the label in the label's
    // colour; empty for a text-only button. `iconAfterText` puts it after.
    property string iconName: ""
    property real iconStrokeWidth: 2
    // Opt-in busy feedback for an icon whose action is still in progress.
    property bool iconSpinning: false
    // The button's own action is under way (saving, checking, exporting): a turning
    // ring takes the icon's place, or leads the label of a button without an icon,
    // until it is over. A sync icon that should itself turn uses iconSpinning instead.
    property bool busy: false
    // The leading Lucide icon filled as well as stroked, and in its own colour instead of the
    // label's when iconColor is set: 提醒与宏's 已收藏 star.
    property bool iconFilled: false
    property color iconColor: "transparent"
    // One of the float's own icons (components/OverlayIcons.js) instead; the
    // result popup's answers use these.
    property string overlayIcon: ""
    property bool iconAfterText: false
    property bool wrapLabel: false
    // A second Lucide icon after the label, for a button that also has a leading one: the
    // external-link mark of a link with its own icon, or a menu button's chevron.
    property string trailingIconName: ""
    // Degrees the leading icon is turned by: the chevron of a button that folds
    // something open (0 closed, 90 open). Not for a busy icon: that is iconSpinning.
    property real iconRotation: 0
    // Degrees the trailing icon is turned by: a menu button's chevron while its menu is open.
    property real trailingIconRotation: 0
    // A short explanation shown while the pointer rests on the button, in the
    // application's bubble (AppToolTip) named after the button (<objectName>Tip);
    // empty for none. Only a button with a tip carries one.
    property string tip: ""
    readonly property int iconSize: compact ? 12 : 14
    // The middle of the leading icon in the button's own coordinates, for an
    // effect a page lays around it (TapBurst).
    readonly property real iconCenterX: iconImage.x + iconImage.width / 2
    readonly property bool hasIcon: (overlayIcon.length > 0 && OverlayIcons.has(overlayIcon))
                                    || (iconName.length > 0 && Lucide.has(iconName))
    readonly property real pixelRatio: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1

    readonly property bool primary: variant === "primary"
    // The primary plate is showing: hover or press, never at rest.
    readonly property bool primaryFilled: primary && live && (down || hovered)
    readonly property bool ghost: variant === "ghost"
    // The other theme's page colours (Theme.inverseBackground/Text): the title
    // bar's 深色 / 浅色 switch.
    readonly property bool inverse: variant === "inverse"
    // activeFocus, not visualFocus: a marker is briefly disabled while Space
    // waits for its reply, and visualFocus drops during that transition.
    property bool keyboardFocusVisible: control.activeFocus
    // Hover fill. At rest a ghost button holds this colour at zero alpha so the
    // hover fade only changes alpha.
    readonly property color hoverColor: Theme.eorzea || !control.ghost
                                        ? Theme.fill : Theme.accentMuted

    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    implicitHeight: compact ? 24 : (Theme.eorzea ? 32 : 30)
    implicitWidth: Math.max(compact ? 44 : 80, contentItem.implicitWidth + (compact ? 20 : 28))
    padding: 0
    // Disabled reads as a `fill` plate and `textMuted` words in both styles; the button
    // is never faded as a whole (docs/ui-design.md §6.2, §6.4).

    // `.btn:active:not(:disabled)`: scale .96; reduced motion keeps the button
    // still, matching prefers-reduced-motion.
    // Animate the painted layers, leaving the native button hit area fixed.
    property real visualScale: Theme.motion && control.down ? 0.96 : 1.0
    Behavior on visualScale { enabled: control.feedbackVisible && Theme.motion;
        SmoothedAnimation { id: pressMotion;
            velocity: -1
            duration: control.feedbackVisible ? Theme.motionControl : 0
            easing.type: Easing.Bezier
            easing.bezierCurve: Theme.curveStandard
        }
    }

    // A button whose icon turns into the tick ("已复制") has done what was asked:
    // the tick swings in from small and tilted and settles a touch past its size,
    // so the answer is seen where the pointer is. Any other icon is simply there.
    onShownIconNameChanged: {
        if (shownIconName !== "check")
            return
        // A sync icon that turns into the tick stands still first.
        iconSpin.rest()
        if (feedbackVisible)
            confirmMotion.play()
    }
    MotionPop {
        id: confirmMotion
        objectName: "buttonConfirmMotion"
        animated: Theme.motion
        duration: Theme.motionBurst
    }

    property bool tipDismissed: false
    onPressedChanged: if (pressed) tipDismissed = true
    onHoveredChanged: if (!hovered) tipDismissed = false
    Loader {
        active: control.tip.length > 0
        sourceComponent: AppToolTip {
            // The Loader holds it; it is placed against the button.
            parent: control
            objectName: control.objectName.length > 0 ? control.objectName + "Tip" : ""
            // A pressed button has been found: its tip stays away until the pointer comes back.
            visible: control.hovered && !control.tipDismissed
            text: control.tip
        }
    }

    background: Rectangle {
        scale: control.visualScale
        readonly property bool active: control.down || control.hovered

        radius: Theme.radiusS
        border.width: control.keyboardFocusVisible
                      ? 3
                      : (control.inverse
                         ? 0
                         : (Theme.eorzea
                            ? (control.ghost ? 0 : 1)
                            : (control.ghost || !control.live ? 0 : 1)))
        border.color: control.keyboardFocusVisible
                      ? (Theme.dark ? "#ffffff" : Theme.accent700)
                      : (Theme.eorzea
                         ? (control.primary
                            ? (control.primaryFilled ? Theme.buttonPrimaryBorder : Theme.accentStrong)
                            : Theme.buttonBorder)
                         : (control.primary
                            ? (active ? Theme.accentStrong : Theme.accent)
                            : Theme.neutral300))
        color: control.inverse ? inverseColor() : (Theme.eorzea ? eorzeaColor() : classicColor())


        function inverseColor() {
            if (!control.live)
                return Theme.fill
            if (!active)
                return Theme.inverseBackground
            // A light plate darkens a touch under the pointer, a dark one lightens.
            return Theme.dark ? Qt.darker(Theme.inverseBackground, 1.06)
                              : Qt.lighter(Theme.inverseBackground, 1.35)
        }

        function eorzeaColor() {
            if (!control.live)
                return control.ghost ? Theme.clear(Theme.fill) : Theme.fill
            if (control.primary)
                return Theme.accentMuted
            if (!control.ghost)
                return Theme.surfaceRaised
            return control.down ? Theme.fillStrong
                                : (control.hovered ? Theme.fill : Theme.clear(Theme.fill))
        }

        function classicColor() {
            if (control.ghost)
                return control.live && active ? control.hoverColor
                                                 : Theme.clear(control.hoverColor)
            if (!control.live)
                return Theme.fill
            if (control.primary)
                return active ? Theme.accentStrong : Theme.accent
            return active ? Theme.fill : Theme.surface
        }

        // btn-primary: the game's dark button plate (Theme.buttonPrimary*).
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, parent.radius - 1)
            visible: Theme.eorzea && control.primary && opacity > 0
            opacity: control.primaryFilled ? 1 : 0
            Behavior on opacity { enabled: control.feedbackVisible && Theme.motion; SmoothedAnimation { velocity: -1; id: primaryOpacityMotion; duration: control.feedbackVisible ? Theme.motionControl : 0 } }
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.buttonPrimaryTop }
                GradientStop { position: 0.55; color: Theme.buttonPrimaryMid }
                GradientStop { position: 1.0; color: Theme.buttonPrimaryBottom }
            }
        }

        // The .btn sheen: linear-gradient(rgba(255,255,255,.06), rgba(0,0,0,.18))
        Rectangle {
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, parent.radius - 1)
            visible: Theme.eorzea && !control.primary && !control.ghost && !control.inverse
            gradient: Gradient {
                GradientStop { position: 0.0; color: "#0fffffff" }
                GradientStop { position: 1.0; color: "#2e000000" }
            }
        }

        Rectangle {
            anchors.fill: parent
            radius: parent.radius
            visible: Theme.eorzea && opacity > 0
            opacity: control.hovered ? 1 : 0
            Behavior on opacity { enabled: control.feedbackVisible && Theme.motion; SmoothedAnimation { velocity: -1; id: hoverOpacityMotion; duration: control.feedbackVisible ? Theme.motionFast : 0 } }
            color: "#1affffff"
        }

        // The custom background replaces Qt Basic's default focus frame; this
        // restores a keyboard-only, high-contrast focus ring for every AppButton.
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: parent.radius + 3
            visible: control.keyboardFocusVisible
            color: Theme.dark ? "#18ffffff" : "#12000000"
            border.width: 3
            border.color: Theme.dark ? "#ffffff" : Theme.accent700
        }
    }

    // The label colour; the icon is drawn in the same one.
    readonly property color foreground: {
        if (!control.live)
            return Theme.textMuted
        if (control.inverse)
            return Theme.inverseText
        if (Theme.eorzea)
            return control.primary
                   ? (control.primaryFilled ? Theme.buttonPrimaryText : Theme.textPrimary)
                   : (control.ghost ? Theme.accentStrong : Theme.buttonText)
        if (control.primary)
            return "#ffffff"
        return control.ghost ? Theme.accent : Theme.textPrimary
    }

    // Laid out by hand rather than in a Row: a Row's implicit width follows its
    // children's *widths*, while the label's width must follow the button's - a
    // binding loop that collapsed the label. Here implicit size reads only
    // implicit sizes.
    contentItem: Item {
        id: content
        scale: control.visualScale

        // The busy ring stands where the icon is while the button is busy.
        readonly property bool slotShown: control.hasIcon || control.busy
        readonly property real iconSpan: slotShown ? iconImage.width : 0
        readonly property real gap: slotShown && label.visible ? 6 : 0
        // The trailing icon with the gap before it.
        readonly property real trailingSpan: trailing.visible ? trailing.width + (label.visible || slotShown ? 6 : 0) : 0
        // The label, not the icons, gives way when the button is narrower than
        // its content.
        readonly property real labelWidth: Math.min(label.implicitWidth,
                                                    Math.max(0, width - iconSpan - gap - trailingSpan))
        readonly property real contentWidth: iconSpan + gap + labelWidth + trailingSpan
        // Not `left`: that is Item's own anchor line.
        readonly property real contentLeft: Math.max(0, (width - contentWidth) / 2)

        implicitWidth: iconSpan + gap + label.implicitWidth + trailingSpan
        implicitHeight: Math.max(slotShown ? iconImage.height : 0, trailing.visible ? trailing.height : 0,
                                 label.implicitHeight)
        // Let baseline-aligned rows use the rendered label, including its vertical centering.
        baselineOffset: label.y + label.baselineOffset

        Image {
            id: iconImage
            objectName: "buttonIcon"
            visible: control.hasIcon && !control.busy
            width: control.iconSize
            height: control.iconSize
            x: control.iconAfterText ? content.contentLeft + content.labelWidth + content.gap
                                     : content.contentLeft
            y: Math.round((parent.height - height) / 2)
            // Rendered at the screen's pixel density so the strokes stay crisp.
            sourceSize: Qt.size(Math.round(control.iconSize * control.pixelRatio),
                                Math.round(control.iconSize * control.pixelRatio))
            source: !control.hasIcon ? ""
                    : control.overlayIcon.length > 0 ? OverlayIcons.source(control.overlayIcon, control.foreground)
                    : Lucide.source(control.shownIconName, control.iconColor.a > 0 ? control.iconColor : control.foreground,
                                    control.iconFilled, control.iconStrokeWidth)
            fillMode: Image.PreserveAspectFit
            smooth: true
            // The tick's entrance. Its tilt is a transform of its own: `rotation`
            // belongs to the spinner below.
            scale: confirmMotion.markScale
            transform: [
                Rotation {
                    origin.x: iconImage.width / 2
                    origin.y: iconImage.height / 2
                    angle: confirmMotion.markAngle
                },
                Rotation {
                    origin.x: iconImage.width / 2
                    origin.y: iconImage.height / 2
                    angle: control.iconRotation
                    Behavior on angle { enabled: control.feedbackVisible && Theme.motion; NumberAnimation { duration: Theme.motionControl; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard } }
                }
            ]

            // Busy: the icon turns, and when the work ends it finishes the turn it
            // is in and comes to rest instead of snapping back.
            MotionSpinSettle {
                id: iconSpin
                objectName: "buttonIconSpin"
                target: iconImage
                spinning: (control.iconSpinning || busyFloor.running) && control.feedbackVisible && iconImage.visible
                animated: Theme.motion
            }
        }

        MotionSpinner {
            objectName: "buttonBusyRing"
            visible: control.busy
            x: iconImage.x
            y: iconImage.y
            width: iconImage.width
            height: iconImage.height
            animated: Theme.motion
            running: control.feedbackVisible
            color: control.foreground
        }

        Image {
            id: trailing
            objectName: "buttonTrailingIcon"
            visible: control.trailingIconName.length > 0 && Lucide.has(control.trailingIconName)
            width: control.iconSize
            height: control.iconSize
            x: content.contentLeft + content.contentWidth - width
            y: Math.round((parent.height - height) / 2)
            sourceSize: iconImage.sourceSize
            source: visible ? Lucide.source(control.trailingIconName, control.foreground) : ""
            fillMode: Image.PreserveAspectFit
            smooth: true
            rotation: control.trailingIconRotation
            Behavior on rotation { enabled: control.feedbackVisible && Theme.motion; NumberAnimation { duration: Theme.motionControl; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard } }
        }

        Text { renderType: Theme.bodyRenderType;
            id: label
            objectName: "buttonLabel"
            textFormat: Text.PlainText
            visible: text.length > 0
            width: content.labelWidth
            height: parent.height
            x: control.iconAfterText ? content.contentLeft
                                     : content.contentLeft + content.iconSpan + content.gap
            text: control.text
            color: control.foreground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            font.pixelSize: Theme.fs(control.compact ? 11 : 13)
            font.weight: Theme.eorzea ? Font.Bold : (control.primary ? Font.DemiBold : Font.Normal)
            font.letterSpacing: Theme.eorzea ? 0.3 : 0
            wrapMode: control.wrapLabel ? Text.Wrap : Text.NoWrap
            elide: control.wrapLabel ? Text.ElideNone : Text.ElideRight
            // A label a narrow row cut short is readable in full; a figure in it keeps its width.
            ElideTip { active: control.tip.length === 0 }
            font.features: ({ "tnum": 1 })
        }
    }

    // While the busy look holds after the work ended, the caller may already have enabled the
    // button again: its presses end here instead of starting the action once more.
    MouseArea {
        objectName: "buttonBusyGuard"
        anchors.fill: parent
        z: 10
        enabled: control.busyShown && control.enabled
        acceptedButtons: Qt.AllButtons
    }
}
