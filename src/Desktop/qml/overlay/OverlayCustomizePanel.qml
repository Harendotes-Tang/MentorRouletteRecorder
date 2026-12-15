pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "../components/Lucide.js" as Lucide
import "../components/OverlayIcons.js" as Icons

// 自定义: the float's own settings, in place of its content; the modules are
// reordered by dragging the grip (or with ↑ / ↓ on it, or the arrows that
// appear on hover) and shown or hidden with a switch. 背景不透明度 and 文字标签
// are below the list. 恢复默认 puts everything back; 完成 returns.
Item {
    id: panel

    required property var ov
    required property var controller
    signal done()
    /// The opacity slider's handle is held: Esc belongs to it (SliderDragCancel), so the
    /// float's own Esc, which closes this panel, yields meanwhile.
    readonly property bool sliderHeld: opacityCancel.held

    implicitHeight: viewport.implicitHeight
    // Hidden, the panel lets go of the keyboard: a grip or the opacity slider keeping it would
    // go on taking ↑ ↓ ← → behind the float's content and write them to the settings
    // (review 2026-12-14, #33). A visible-only change keeps the focus; disabling drops it.
    enabled: visible
    onVisibleChanged: if (!visible) list.cancelDrag(false)

    ScrollView {
        id: viewport
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth
        implicitHeight: column.implicitHeight
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        ColumnLayout {
            id: column
            width: viewport.availableWidth
            spacing: 12

            ColumnLayout {
                spacing: 2
                Text { text: qsTr("自定义浮窗"); color: Theme.textPrimary; font.pixelSize: Theme.fs(13); font.weight: Font.Bold }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("拖动排序，开关控制显示")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }

            // ---------------------------------------------------- 模块列表 --
            ColumnLayout {
                id: list
                Layout.fillWidth: true
                spacing: 3

                property string dragKey: ""
                property int dragFrom: -1
                property int dragTo: -1
                property real dragOffset: 0
                /// The carried row has been let go and is settling into its slot (or
                /// back into its own); the order changes when it has landed.
                property bool dropping: false
                readonly property real pitch: 34 + spacing
                // The rows are rebuilt after every change; the control that had the
                // keyboard gets it back on the new row of the same module.
                property string focusKey: ""
                property string focusPart: ""
                function keepFocus(key, part) { focusKey = key; focusPart = part }
                // ↑ / ↓ move a module at once: each rebuilt row glides from the place
                // its module held (MotionSlide). Rows are 34 px apart plus spacing, so
                // the old place is the old index; a drag has already shown the order.
                property var slideFrom: ({})
                function moveBy(key, step) {
                    const rows = panel.controller.moduleRows
                    const before = {}
                    for (let i = 0; i < rows.length; ++i) before[rows[i].key] = i
                    slideFrom = before
                    panel.controller.moveModule(key, step)
                    Qt.callLater(function() { list.slideFrom = ({}) })
                }

                // While a row is carried its own slot closes up and the gap it would land
                // in is only marked (the drop line, the neighbours leaning away:
                // motion/MotionDragRipple); once it is let go the rows open its slot.
                function shiftFor(index) {
                    if (dragFrom < 0 || index === dragFrom) return 0
                    if (!dropping) return index > dragFrom ? -pitch : 0
                    if (dragFrom < dragTo && index > dragFrom && index <= dragTo) return -pitch
                    if (dragFrom > dragTo && index >= dragTo && index < dragFrom) return pitch
                    return 0
                }

                /// The carried row was let go (\a commit) or its drag was cancelled: a cancelled
                /// drag settles back into its own slot and changes nothing.
                function releaseDrag(commit) {
                    if (dragKey.length === 0 || dropping) return
                    if (!commit) dragTo = dragFrom
                    if (Theme.motionFast <= 0) { finishDrag(); return }
                    dropping = true
                    dragOffset = (dragTo - dragFrom) * pitch
                    dropSettle.restart()
                }
                function finishDrag() {
                    dropSettle.stop()
                    const key = dragKey
                    const to = dragTo
                    const from = dragFrom
                    dropping = false
                    dragKey = ""
                    dragFrom = -1
                    dragTo = -1
                    dragOffset = 0
                    if (key.length > 0 && to !== from) panel.controller.moveModuleTo(key, to)
                }
                /// End a drag at once. A row still carried moves nothing: the panel was hidden
                /// (Esc, 完成, the float hidden) or the window lost focus. A row already let go
                /// lands as dropped, unless \a stale: the module list changed under it, so its
                /// indexes no longer name the slots it showed.
                function cancelDrag(stale) {
                    if (dragKey.length === 0) return
                    if (!dropping || stale) dragTo = dragFrom
                    finishDrag()
                }
                readonly property bool windowActive: !Window.window || Window.window.active
                onWindowActiveChanged: if (!windowActive) cancelDrag(false)
                Connections {
                    target: panel.controller
                    function onModulesChanged() { list.cancelDrag(true) }
                }
                Timer {
                    id: dropSettle
                    interval: Theme.motionFast + 20
                    onTriggered: list.finishDrag()
                }
                // The neighbours of the gap lean away from it, the nearest furthest and first.
                MotionDragRipple {
                    id: moduleRipple
                    objectName: "floatingModuleRipple"
                    animated: Theme.motion
                    amplitude: 8
                    dragged: list.dropping ? -1 : list.dragFrom
                    gap: list.dragFrom < 0 || list.dropping ? -1
                         : (list.dragTo <= list.dragFrom ? list.dragTo : list.dragTo + 1)
                }
                // Takes no room in the column: it only gives the drop line the list's own origin.
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 0
                    Layout.bottomMargin: -list.spacing
                    z: 3
                    MotionDropLine {
                        objectName: "floatingModuleDropLine"
                        animated: Theme.motion
                        vertical: true
                        shown: list.dragKey.length > 0 && !list.dropping && list.dragTo !== list.dragFrom
                        position: list.dragTo * list.pitch - list.spacing / 2
                        x: 8
                        length: parent.width - 16
                        color: Qt.rgba(Theme.textPrimary.r, Theme.textPrimary.g, Theme.textPrimary.b, 0.3)
                    }
                }

                Repeater {
                    model: panel.controller.moduleRows
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        required property int index
                        readonly property string key: modelData.key
                        readonly property bool on: modelData.on === true
                        readonly property bool dragging: list.dragKey === key

                        Layout.fillWidth: true
                        implicitHeight: 34
                        radius: Theme.radiusS
                        color: dragging ? Theme.fillStrong : Theme.insetBackground
                        border.width: 1
                        border.color: dragging ? (Theme.eorzea ? Theme.gold3 : Theme.accent) : Theme.insetBorder
                        z: dragging ? 2 : 0
                        transform: [
                            Translate {
                                // Carried: follows the pointer, pulled aside so it never hides
                                // where it will land; it glides only once it has been let go.
                                x: row.dragging && !list.dropping ? 10 : 0
                                y: row.dragging ? list.dragOffset : list.shiftFor(row.index)
                                Behavior on x { NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutBack } }
                                Behavior on y {
                                    enabled: list.dragKey.length > 0 && (!row.dragging || list.dropping)
                                    NumberAnimation { duration: Theme.motionFast; easing.type: Easing.OutCubic }
                                }
                            },
                            MotionRippleLean { group: moduleRipple; index: row.index; vertical: true },
                            MotionSlide {
                                id: slide
                                animated: Theme.motion && row.visible
                                duration: Theme.motionRoll
                                easingCurve: Theme.curveStandard
                            }
                        ]
                        Component.onCompleted: {
                            const was = list.slideFrom[key]
                            if (was !== undefined && was !== index)
                                slide.from((was - index) * list.pitch)
                            if (list.focusKey !== key) return
                            const part = list.focusPart
                            list.focusKey = ""
                            list.focusPart = ""
                            Qt.callLater(function() {
                                const target = part === "up" ? upButton : part === "down" ? downButton
                                             : part === "switch" ? moduleSwitch : handle
                                target.forceActiveFocus()
                            })
                        }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 2
                            anchors.rightMargin: 6
                            spacing: 7

                            // `.cz-handle`: the grip. Drag it, or press ↑ / ↓ on it.
                            Rectangle {
                                id: handle
                                objectName: "floatingDragHandle_" + row.key
                                Layout.preferredWidth: 18
                                Layout.preferredHeight: 26
                                radius: Theme.radiusXs
                                color: handleHover.hovered || activeFocus ? Theme.fill : "transparent"
                                activeFocusOnTab: true
                                Accessible.role: Accessible.Button
                                Accessible.name: qsTr("拖动排序") + " · " + row.modelData.title
                                OverlayIcon { anchors.centerIn: parent; name: "grip"; color: handleHover.hovered || handle.activeFocus ? Theme.textPrimary : Theme.textSecondary }
                                HoverHandler { id: handleHover; cursorShape: Qt.OpenHandCursor }
                                OverlayToolTip { visible: handleHover.hovered && list.dragKey.length === 0; text: qsTr("拖动排序") }
                                Keys.onUpPressed: function(event) { list.keepFocus(row.key, "handle"); list.moveBy(row.key, -1); event.accepted = true }
                                Keys.onDownPressed: function(event) { list.keepFocus(row.key, "handle"); list.moveBy(row.key, 1); event.accepted = true }
                                DragHandler {
                                    id: drag
                                    target: null
                                    yAxis.enabled: true
                                    xAxis.enabled: false
                                    cursorShape: Qt.ClosedHandCursor
                                    enabled: !list.dropping
                                    // The list scrolls; a grip drag is never a flick.
                                    grabPermissions: PointerHandler.CanTakeOverFromItems
                                                     | PointerHandler.CanTakeOverFromHandlersOfDifferentType
                                                     | PointerHandler.ApprovesTakeOverByHandlersOfSameType
                                    onActiveChanged: {
                                        if (!active) return
                                        list.dragKey = row.key
                                        list.dragFrom = row.index
                                        list.dragTo = row.index
                                        list.dragOffset = 0
                                    }
                                    // A release and a cancelled grab both end with active false, before
                                    // canceled() is emitted; only the grab transition tells them apart.
                                    onGrabChanged: function(transition, point) {
                                        if (list.dragKey !== row.key) return
                                        if (transition === PointerDevice.UngrabExclusive) list.releaseDrag(true)
                                        else if (transition === PointerDevice.CancelGrabExclusive) list.releaseDrag(false)
                                    }
                                    onTranslationChanged: {
                                        if (!active) return
                                        list.dragOffset = translation.y
                                        const rows = panel.controller.moduleRows.length
                                        list.dragTo = Math.max(0, Math.min(rows - 1, list.dragFrom + Math.round(translation.y / list.pitch)))
                                    }
                                }
                            }

                            OverlayIcon {
                                objectName: "floatingModuleIcon_" + row.key
                                name: row.key === "progress" ? "progress" : row.key === "current_duty" ? "current"
                                    : row.key === "elapsed" ? "time" : row.key === "dungeons" ? "duty"
                                    : row.key === "jobs" ? "roles" : row.key === "pending_work" ? "pending" : ""
                                // 排本次数 has no mark of the float's own; the bundled Lucide
                                // history mark, not 待处理's inbox (review L3-3).
                                source: row.key === "attempts" ? Lucide.source("history", color)
                                      : row.key === "duty_notes" ? Lucide.source("notebook-pen", color)
                                      : name.length > 0 ? Icons.source(name, color) : ""
                                // A module that is turned off reads in quieter colours, never faded
                                // (docs/ui-design.md §6.4: text at rest stays opaque).
                                color: row.on ? Theme.textSecondary : Theme.textMuted
                                Layout.alignment: Qt.AlignVCenter
                            }

                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: 0
                                Text {
                                    objectName: "floatingModuleTitle_" + row.key
                                    Layout.fillWidth: true
                                    text: row.modelData.title
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    ElideTip { floating: true }
                                    color: row.on ? Theme.textPrimary : Theme.textSecondary
                                    font.pixelSize: Theme.fs(12.5)
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: text.length > 0
                                    text: row.modelData.hint || ""
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    ElideTip { floating: true }
                                    color: row.on ? Theme.textSecondary : Theme.textMuted
                                    font.pixelSize: Theme.fs(10.5)
                                }
                            }

                            // `.cz-arrows`: shown while the pointer is on the row.
                            RowLayout {
                                spacing: 1
                                opacity: rowHover.hovered || upButton.activeFocus || downButton.activeFocus ? 1 : 0
                                Behavior on opacity { NumberAnimation { duration: Theme.motionFast } }
                                OverlayIconButton {
                                    id: upButton
                                    objectName: "floatingMoveUp_" + row.key
                                    iconName: "arrow-up"
                                    buttonSize: 20
                                    tip: qsTr("上移")
                                    enabled: row.index > 0
                                    onClicked: { list.keepFocus(row.key, "up"); list.moveBy(row.key, -1) }
                                }
                                OverlayIconButton {
                                    id: downButton
                                    objectName: "floatingMoveDown_" + row.key
                                    iconName: "arrow-down"
                                    buttonSize: 20
                                    tip: qsTr("下移")
                                    enabled: row.index < panel.controller.moduleRows.length - 1
                                    onClicked: { list.keepFocus(row.key, "down"); list.moveBy(row.key, 1) }
                                }
                            }

                            ToggleSwitch {
                                id: moduleSwitch
                                objectName: "floatingModuleToggle_" + row.key
                                Layout.alignment: Qt.AlignVCenter
                                scale: 0.9
                                accessibleName: row.modelData.title
                                checked: row.on
                                onToggled: { if (activeFocus) list.keepFocus(row.key, "switch"); panel.controller.toggleModule(row.key) }
                            }
                        }
                        HoverHandler { id: rowHover }
                    }
                }
            }

            // ---------------------------------------------------- 不透明度 --
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                RowLayout {
                    Layout.fillWidth: true
                    Text { text: qsTr("背景不透明度"); color: Theme.textPrimary; font.pixelSize: Theme.fs(12); font.weight: Font.DemiBold }
                    Item { Layout.fillWidth: true }
                    Text {
                        textFormat: Text.PlainText
                        text: Math.round(panel.controller.opacity * 100) + "%"
                        color: panel.ov.accent
                        font.pixelSize: Theme.fs(12)
                        font.weight: Font.DemiBold
                        font.family: Theme.figureFamily
                        font.features: ({ "tnum": 1 })
                    }
                }
                Slider {
                    id: opacitySlider
                    objectName: "floatingOpacitySlider"
                    Layout.fillWidth: true
                    from: 30
                    to: 100
                    stepSize: 1
                    snapMode: Slider.SnapAlways
                    focusPolicy: Qt.TabFocus
                    Accessible.name: qsTr("背景不透明度")
                    // Dragging writes Slider.value; the Binding keeps it a view of the setting.
                    Binding {
                        target: opacitySlider
                        property: "value"
                        value: Math.round(panel.controller.opacity * 100)
                        restoreMode: Binding.RestoreNone
                    }
                    background: Rectangle {
                        x: opacitySlider.leftPadding
                        y: opacitySlider.topPadding + opacitySlider.availableHeight / 2 - height / 2
                        width: opacitySlider.availableWidth
                        height: 4
                        radius: 2
                        color: Theme.fillStrong
                        Rectangle {
                            width: opacitySlider.visualPosition * parent.width
                            height: parent.height
                            radius: 2
                            color: panel.ov.accent
                        }
                    }
                    // Cards 12 / 18 (sliders): the handle grows while it is held and the fill
                    // follows it. It grows by size, not scale, so it stays a crisp circle.
                    handle: Rectangle {
                        objectName: "floatingOpacityHandle"
                        x: opacitySlider.leftPadding + opacitySlider.visualPosition * (opacitySlider.availableWidth - width)
                        y: opacitySlider.topPadding + opacitySlider.availableHeight / 2 - height / 2
                        width: opacitySlider.pressed ? 20 : 16
                        height: width
                        radius: width / 2
                        Behavior on width { enabled: Theme.motion; NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                        color: panel.ov.accent
                        border.width: 2
                        border.color: Theme.surface
                    }
                    onMoved: panel.controller.opacity = Math.round(value) / 100
                    // It writes live, so a drag given up (Esc, the window losing the focus,
                    // the panel closed while held) puts the opacity back, as in 设置.
                    SliderDragCancel {
                        id: opacityCancel
                        slider: opacitySlider
                        value: Math.round(panel.controller.opacity * 100)
                        onRestore: function(start) { panel.controller.opacity = Math.round(start) / 100 }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("只影响底板，文字和图形始终清晰")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(11)
                    wrapMode: Text.WordWrap
                }
            }

            // ---------------------------------------------------- 文字标签 --
            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Text { text: qsTr("文字标签"); color: Theme.textPrimary; font.pixelSize: Theme.fs(12); font.weight: Font.DemiBold }
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("显示模块名和图例名称；关闭时鼠标悬停查看")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fs(11)
                        wrapMode: Text.WordWrap
                    }
                }
                ToggleSwitch {
                    objectName: "floatingLabelsToggle"
                    Layout.alignment: Qt.AlignTop
                    accessibleName: qsTr("文字标签")
                    checked: panel.controller.labels
                    onToggled: function(value) { panel.controller.labels = value }
                }
            }

            // ---------------------------------------------------- 页脚 --
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                AppButton {
                    objectName: "floatingCustomizationReset"
                    variant: "ghost"
                    compact: true
                    text: qsTr("恢复默认")
                    onClicked: panel.controller.reset()
                }
                Item { Layout.fillWidth: true }
                AppButton {
                    objectName: "floatingCustomizationDone"
                    variant: "primary"
                    compact: true
                    text: qsTr("完成")
                    onClicked: panel.done()
                }
            }
        }
    }
}
