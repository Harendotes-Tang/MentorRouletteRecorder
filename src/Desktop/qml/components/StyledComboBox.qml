import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "Lucide.js" as Lucide

ComboBox {
    id: control

    // Popup rows show `job_id`'s framed glyph and its role icon; the closed
    // field keeps the plain text.
    property bool showJobIcons: false
    // Opt in only for short, bounded option lists. A long catalogue (e.g.
    // calendar years) should still be measured lazily when its popup opens.
    property bool fitOptions: false
    FontMetrics {
        id: valueFontMetrics
        font: valueRoll.font
    }
    readonly property real fittedOptionWidth: fitOptions ? measureOptions() : 0
    function measureOptions() {
        Theme.trackBindingDependency(control.model)
        Theme.trackBindingDependency(control.textRole)
        Theme.trackBindingDependency(valueFontMetrics.font)
        let widest = 0
        for (let i = 0; i < control.count; ++i) {
            const label = control.textAt(i)
            widest = Math.max(widest, valueFontMetrics.advanceWidth(label), valueFontMetrics.boundingRect(label).width)
        }
        return widest
    }
    // Optional group headers in the popup: the model role that groups the rows
    // (rows of one group must be adjacent) and the header text for a value.
    property string sectionRole: ""
    property var sectionLabel: function(value) { return value }

    focusPolicy: Qt.TabFocus
    implicitHeight: Theme.eorzea ? 32 : 30

    // 界面语言: a switch rebuilds every model that holds translated text, and a
    // ComboBox jumps to its first row whenever its model is replaced. The row on
    // show before the switch is put back once the switch has settled (the rebuilt
    // model lists the same rows). An instance whose currentIndex is a binding keeps
    // it right by wrapping it in Theme.live(); the put-back then finds nothing to
    // do. One whose binding must never be overwritten turns this off.
    property bool keepsRowAcrossLanguages: true
    property int settledIndex: -1
    // With a valueRole the row is found again by its value, so a model that
    // comes back in another order (the voice list is sorted for the language)
    // still lands on the same entry; without one, by its position.
    property var settledValue: undefined
    // Whether the model was replaced since the row last settled: until it is, the row on
    // show is the one to keep, even when it was picked in this same turn and has not
    // settled yet (a zone or language switch right after it would otherwise undo it).
    property bool modelReplaced: false
    function settleIndex() {
        control.settledIndex = control.currentIndex
        control.settledValue = control.valueRole.length > 0 ? control.currentValue : undefined
        control.modelReplaced = false
    }
    onCurrentIndexChanged: Qt.callLater(control.settleIndex)
    // A replaced model puts ComboBox back on its first row before modelChanged; the
    // roll that started is cut short here (rollHold), so the swap shows no motion.
    onModelChanged: { control.modelReplaced = true; control.forgetOptionWidth(); rollHold.restart() }
    // Other options, or other words for them: the list measures them when it next opens.
    function forgetOptionWidth() { popup.widestText = -1 }
    onCountChanged: control.forgetOptionWidth()
    onTextRoleChanged: control.forgetOptionWidth()
    Component.onCompleted: control.settleIndex()
    function keepRow() {
        control.forgetOptionWidth()
        rollHold.restart()
        if (!control.keepsRowAcrossLanguages)
            return
        if (!control.modelReplaced)
            control.settleIndex()
        const keptIndex = control.settledIndex
        const keptValue = control.settledValue
        Qt.callLater(function() {
            const kept = keptValue !== undefined ? control.indexOfValue(keptValue) : keptIndex
            if (kept >= 0 && kept < control.count && control.currentIndex !== kept)
                control.currentIndex = kept
        })
    }
    Connections {
        target: Theme
        function onLangRevisionChanged() { control.keepRow() }
    }
    // 显示时区: Runtime.fmt is announced again, so a model built through it is rebuilt
    // as on a language switch; the row on show stays.
    Connections {
        target: Runtime
        function onFmtChanged() { control.keepRow() }
    }

    // UI Moments 08, card 32: the rows of an opening list resolve top to bottom
    // (motion/MotionRowReveal). They are revealed from the first row in view, once the
    // list has been laid out and scrolled to the current row; rows created later
    // (scrolling, a model change) are simply there. A custom `delegate` takes part by
    // making its contentItem a MotionRowReveal { row: box.revealRow(delegateItem);
    // count: box.revealCount; shown: box.rowsShown; animated: Theme.motion && box.rowsRevealing }
    // and exposing `revealProgress`, as DateField's year list does. `revealCount` is the
    // number of rows in view as the list opens, so a long list opens in the same time as
    // a short one (Theme.motionListReveal).
    property bool rowsShown: false
    property bool rowsRevealing: false
    property int revealCount: 0
    function revealRow(item) {
        const view = item ? item.ListView.view : null
        if (!view || item.height <= 0)
            return 0
        return Math.max(0, Math.round((item.y - view.contentY) / item.height))
    }
    // The rows a list shows now: one past the highest revealRow of a row in view; 0 for a
    // popup whose content is not a list (its rows then keep the kit's own capped stagger).
    function rowsInView(view) {
        if (!view || typeof view.itemAtIndex !== "function")
            return 0
        const bottom = view.contentY + view.height
        let rows = 0
        for (let index = 0; index < view.count; ++index) {
            const item = view.itemAtIndex(index)
            if (item && item.y < bottom && item.y + item.height > view.contentY)
                rows = Math.max(rows, control.revealRow(item) + 1)
        }
        return rows
    }
    function armRows(showing) {
        rowRevealWindow.stop()
        control.rowsRevealing = false
        control.rowsShown = showing && !Theme.motion
        if (!showing || !Theme.motion)
            return
        Qt.callLater(function() {
            if (!control.popup || !control.popup.visible || control.rowsShown)
                return
            // Rows made and placed now, so each is revealed from its place in view.
            const view = control.popup.contentItem
            if (view && typeof view.forceLayout === "function")
                view.forceLayout()
            control.revealCount = control.rowsInView(view)
            control.rowsRevealing = true
            control.rowsShown = true
            rowRevealWindow.restart()
        })
    }
    // Also for a popup a page puts in place of this one (it then plays its own
    // transitions); rows of the box's delegate in it are revealed the same way.
    Connections {
        target: control.popup
        function onVisibleChanged() { control.armRows(control.popup.visible) }
    }
    Timer {
        id: rowRevealWindow
        interval: Theme.motionListReveal
        onTriggered: control.rowsRevealing = false
    }

    delegate: ItemDelegate {
        id: option

        required property var model
        required property int index
        readonly property real revealProgress: reveal.progress

        width: ListView.view ? ListView.view.width : control.width
        height: 34
        highlighted: control.highlightedIndex === index

        // UI Moments 08, card 32: every row has its own plate. The row the pointer or the
        // keys reach fades its plate in while the row they left fades its out, each in its
        // place (motion/MotionRowHighlight); the plate comes in with its row's reveal.
        background: MotionRowHighlight {
            objectName: "comboRowHighlight"
            radius: Theme.radiusXs
            color: Theme.fill
            active: option.highlighted
            animated: Theme.motion
            opacity: level * option.revealProgress
            transform: Translate { y: (option.revealProgress - 1) * reveal.offset }
        }

        contentItem: MotionRowReveal {
            id: reveal
            row: control.revealRow(option)
            count: control.revealCount
            shown: control.rowsShown
            animated: Theme.motion && control.rowsRevealing
            implicitWidth: optionRow.implicitWidth
            implicitHeight: optionRow.implicitHeight

            RowLayout {
                id: optionRow
                anchors.fill: parent
                spacing: 7

                Loader {
                    active: control.showJobIcons
                    visible: active
                    sourceComponent: JobIcon {
                        objectName: "comboJobIcon"
                        jobId: option.model.job_id !== undefined ? option.model.job_id : null
                        size: 20
                    }
                }

                Text { renderType: Theme.bodyRenderType;
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: control.textRole.length > 0 ? (option.model[control.textRole] || "")
                                                      : String(option.model.modelData || "")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(13)
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    ElideTip {}
                }

                Loader {
                    active: control.showJobIcons
                    visible: active
                    sourceComponent: RoleIcon {
                        objectName: "comboRoleIcon"
                        role: Runtime.jobs.roleGroup(option.model.job_id !== undefined ? option.model.job_id : null)
                        size: 18
                    }
                }
            }
        }
    }

    background: Rectangle {
        radius: Theme.radiusS
        color: Theme.eorzea
               ? (Theme.dark ? "#47000000" : "#8cffffff")
               : (control.enabled ? Theme.surface : Theme.fill)
        border.width: 1
        border.color: control.activeFocus
                      ? (Theme.eorzea ? Theme.gold : Theme.accent)
                      : (control.hovered && control.enabled
                         ? Theme.neutral400
                         : (Theme.eorzea ? Theme.border : Theme.neutral300))
        // `.input:hover:not(:focus)`: neutral-400 in both styles, faded on --dur.
        Behavior on border.color { ColorAnimation { duration: Theme.motionControl } }

        // workbench `.input:focus-visible`: 3 px accent-100 ring outside the frame.
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: parent.radius + 3
            visible: !Theme.eorzea && control.activeFocus
            color: "transparent"
            border.width: 3
            border.color: Theme.accentMuted
        }
    }

    // Open while the list is on screen and takes input. The box's own list and the lists the
    // pages put in place of it leave at once; `enabled` is still read so that a page's popup
    // given an exit with its input switched off (motion/MotionDropdownExit) would count as
    // closed, and turn the chevron back, as that exit starts.
    readonly property bool listOpen: control.popup.visible && control.popup.enabled
    // Seen: the chevron turns only on screen; on a hidden page or in a hidden window it is
    // at its new angle at once. A minimised window is hidden too, as for StatusPulse,
    // OverlayBar and HistoryFilterButton (review RV-QML-6).
    readonly property bool feedbackVisible: visible && (!Window.window
        || (Window.window.visible && Window.window.visibility !== Window.Minimized))

    // The value on show rolls to a newly chosen one (motion/MotionValueRoll): up when the
    // choice lies further down the list, down when further up. Only a change the player
    // makes here rolls (from the list, or keys / the wheel on the field); a value set from
    // outside, a model rebuilt for another 界面语言 or 显示时区, or a new width that elides
    // the text differently is shown at once.
    Timer { id: rollHold; interval: 100 }
    contentItem: Item {
        implicitWidth: Math.ceil(Math.max(naturalMetrics.advanceWidth, control.fittedOptionWidth)) + 10 + 24
        implicitHeight: valueRoll.implicitHeight

        // The width the value wants. Kept apart from valueMetrics: a TextMetrics notifies
        // all its results together, so reading the natural width from the one that elides
        // to the field's width would loop (width -> elideWidth -> advanceWidth -> width).
        TextMetrics {
            id: naturalMetrics
            font: valueRoll.font
            text: control.displayText
        }

        MotionValueRoll {
            id: valueRoll
            objectName: "comboValueRoll"
            x: 10
            width: Math.max(0, parent.width - 10 - 24)
            height: implicitHeight
            anchors.verticalCenter: parent.verticalCenter
            // MotionValueRoll does not elide: it is given the text already elided.
            text: valueMetrics.elidedText
            order: control.currentIndex
            color: Theme.textPrimary
            font.pixelSize: Theme.fs(13)
            animated: Theme.motion && !rollHold.running
                      && (valueRoll.rolling || control.popup.visible || control.activeFocus || control.hovered)
        }
        TextMetrics {
            id: valueMetrics
            font: valueRoll.font
            text: control.displayText
            elide: Text.ElideRight
            elideWidth: valueRoll.width
            onElideWidthChanged: rollHold.restart()
            onFontChanged: rollHold.restart()
        }
    }

    indicator: Image {
        width: 12
        height: 12
        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: parent.verticalCenter
        source: Lucide.source("chevron-down", Theme.eorzea ? Theme.gold : Theme.textSecondary)
        sourceSize: Qt.size(24, 24)
        // Card 32's chevron (motion/MotionChevron): half a turn through "pointing left"
        // in ~200 ms, back as soon as the list closes.
        rotation: control.listOpen ? 180 : 0
        Behavior on rotation { enabled: Theme.motion && control.feedbackVisible; NumberAnimation { duration: Theme.motionControl; easing.type: Easing.OutCubic } }
    }

    popup: Popup {
        id: popup

        // UI Moments 08, card 32: the list grows out of the field's edge it touches while it
        // fades in. It has no exit: a Popup that is still fading out takes every press
        // inside its outline, even disabled (Qt's QQuickPopupPrivate::blockInput), so a click
        // on whatever the list covered was lost for ~200 ms after a choice. The owner's rule:
        // a popup whose exit would eat clicks gets an entrance only. `enabled` stays
        // unbound: MotionDropdownEnter sets it.
        transformOrigin: placement.above ? Popup.Bottom : Popup.Top
        modal: false
        dim: false
        enter: MotionDropdownEnter { animated: Theme.motion; duration: Theme.motionMedium }

        // 列表不设高度上限时会超出窗口，下半部分既无法查看也无法点击；
        // 封顶后其余选项由滚动条访问。
        readonly property int maxHeight: 340
        // 下方放不下时改在空间更大的一侧弹出，并把高度限制在那一侧的余量内；
        // 每次弹出前重新判断（PopupPlacement）。The decision uses the list's real
        // height: the rows are made in onAboutToShow (`listing`) and laid out before
        // place() reads it, and never less than one 34 px row per option, so a long
        // list near the window's bottom opens upward.
        readonly property bool above: placement.above
        readonly property real wantedHeight: Math.min(Math.max(contentItem.implicitHeight, control.count * 34) + 8,
                                                      popup.maxHeight)
        property bool listing: false
        onClosed: popup.listing = false
        property PopupPlacement placement: PopupPlacement { id: placement; anchor: control; popup: popup }

        y: placement.above ? -popup.implicitHeight - placement.gap : control.height + placement.gap
        // At least the field's width, wider when an option needs it, so the
        // narrow filter boxes (86 px) never elide an option.
        width: Math.max(control.width, popup.widestOption)
        implicitHeight: Math.min(popup.wantedHeight, placement.room)
        padding: 4

        property real widestOption: 0
        // The widest option's text, -1 until measured. Measured again only once the options
        // may have changed (control.forgetOptionWidth): DateField's year box has 9900 of them
        // and laid each out on every opening (review 2026-12-16).
        property real widestText: -1
        onAboutToShow: {
            popup.listing = true
            optionList.forceLayout()
            placement.place(popup.wantedHeight)
            if (control.fitOptions) {
                popup.widestText = control.fittedOptionWidth
            } else if (popup.widestText < 0) {
                let widest = 0
                for (let index = 0; index < control.count; ++index) {
                    optionMetrics.text = control.textAt(index)
                    widest = Math.max(widest, optionMetrics.width)
                }
                popup.widestText = widest
            }
            // Row padding, the popup's own padding and the scroll bar's lane;
            // the job glyphs when the rows carry them.
            popup.widestOption = Math.ceil(popup.widestText) + 8 + 16 + 12 + (control.showJobIcons ? 20 + 18 + 14 : 0)
        }
        TextMetrics {
            id: optionMetrics
            font.pixelSize: Theme.fs(13)
            onFontChanged: control.forgetOptionWidth()
        }

        contentItem: ListView {
            id: optionList
            clip: true
            implicitHeight: contentHeight
            model: popup.listing || popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            // 打开时将当前项滚入视野，否则选中项可能位于高度上限之外。
            onVisibleChanged: if (visible && currentIndex >= 0) positionViewAtIndex(currentIndex, ListView.Contain)
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
            // Only a box that names a sectionRole gets headers; an empty
            // property sections a string-list model on the row text itself,
            // giving every option its own heading.
            section.property: control.sectionRole
            section.criteria: ViewSection.FullString
            section.delegate: control.sectionRole.length > 0 ? sectionHeader : null

            Component {
                id: sectionHeader

                Text { renderType: Theme.bodyRenderType;
                    required property string section

                    objectName: "comboSectionHeader"
                    width: ListView.view ? ListView.view.width : control.width
                    topPadding: 6
                    bottomPadding: 3
                    leftPadding: 8
                    text: control.sectionLabel(section)
                    textFormat: Text.PlainText
                    color: Theme.textMuted
                    font.pixelSize: Theme.fs(11)
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
            }
        }

        background: Rectangle {
            radius: Theme.radiusS
            color: Theme.surface
            border.width: 1
            border.color: Theme.eorzea ? Theme.gold3 : Theme.border
        }
    }
}
