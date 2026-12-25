pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// Step 2 of the record wizard (EditRunDialog): 副本 and 职业.
//
// Only the view lives here; the option lists, the filters and the selection
// belong to the dialog (`wizard`), so every step reads one set of state.
ColumnLayout {
    id: step

    required property var wizard
    required property Flickable viewport

    spacing: 16

    /// Scrolls the duty list to the chosen row, or to the top when the current
    /// filters hide it.
    function showSelection() {
        const rows = step.wizard.visibleDuties
        if (rows.length === 0) return
        const selected = rows.findIndex(row => row.option_index === step.wizard.dutyIndex)
        dutyList.currentIndex = Math.max(0, selected)
        dutyList.positionViewAtIndex(dutyList.currentIndex, ListView.Contain)
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !step.wizard.canCorrectRegion
        FieldLabel { text: qsTr("记录区服") }
        StyledComboBox {
            objectName: "manualRunRegion"
            Layout.fillWidth: true
            model: step.wizard.regionOptions
            textRole: "text"
            enabled: !step.wizard.editMode
            currentIndex: {
                for (let i = 0; i < model.length; ++i)
                    if (model[i].value === step.wizard.recordRegion) return i
                return 0
            }
            onActivated: function(index) { step.wizard.selectRegion(model[index].value) }
            Accessible.name: qsTr("记录区服")
        }
    }

    ColumnLayout {
        Layout.fillWidth: true
        visible: step.wizard.canCorrectRegion
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            FieldLabel { text: qsTr("记录区服") }
            StyledComboBox {
                id: regionCorrection
                objectName: "correctRunRegion"
                readonly property var regionChoices: [{ value: "", text: step.wizard.recordRegionText }].concat(
                    step.wizard.regionOptions.filter(option => option.value !== "UNKNOWN"
                                                     && option.value !== step.wizard.recordRegion))
                readonly property int selectedIndex: Math.max(0, regionChoices.findIndex(
                    option => option.value === step.wizard.assignmentRegion))
                Layout.fillWidth: true
                model: regionChoices
                textRole: "text"
                valueRole: "value"
                keepsRowAcrossLanguages: false
                currentIndex: selectedIndex
                Accessible.name: qsTr("记录区服")
                onActivated: function(index) {
                    step.wizard.selectAssignmentRegion(valueAt(index))
                    regionCorrection.currentIndex = Qt.binding(function() { return regionCorrection.selectedIndex })
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: step.wizard.hasRegionAssignment
            FieldLabel { text: qsTr("目标角色") }
            Loader {
                id: destination
                readonly property CharacterSelector selector: item as CharacterSelector
                Layout.fillWidth: true
                active: step.wizard.hasRegionAssignment
                sourceComponent: CharacterSelector {
                    objectName: "correctRunProfile"
                    region: step.wizard.assignmentRegion
                    selection: step.wizard.assignmentProfileId
                    includeAll: true
                    allLabel: qsTr("请选择目标角色")
                    Accessible.name: qsTr("目标角色")
                    onProfilePicked: function(profileId) { step.wizard.selectAssignmentProfile(profileId) }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: !!destination.selector && destination.selector.profiles.length === 0
            text: qsTr("目标区服还没有角色，可在「设置 › 成就」中添加。")
            textFormat: Text.PlainText
            color: Theme.textSecondary
            wrapMode: Text.WordWrap
        }

        Text {
            Layout.fillWidth: true
            visible: step.wizard.assignmentBaselineChanged
            text: step.wizard.assignmentProgressText
            textFormat: Text.PlainText
            color: Theme.orangeText
            wrapMode: Text.WordWrap
        }

        Text {
            Layout.fillWidth: true
            visible: step.wizard.assignmentHasDutyEdit
            text: qsTranslate("EditRunDialog", "请先保存区服与角色，再按目标区服更正副本。")
            textFormat: Text.PlainText
            color: Theme.orangeText
            wrapMode: Text.WordWrap
        }

        SelectionCheckBox {
            objectName: "correctRunBaselineOverlap"
            Layout.fillWidth: true
            visible: step.wizard.assignmentCanOverlap
            text: qsTr("该场通关已包含在目标起始次数（%1）中")
                  .arg(step.wizard.assignmentExpectedBaseline)
            checked: step.wizard.assignmentBaselineIncludesRun
            onToggled: step.wizard.assignmentBaselineIncludesRun = checked
        }
    }

    // ------------------------------------------------------------ 副本 --
    ColumnLayout {
        Layout.fillWidth: true
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            CardKicker {
                Layout.fillWidth: false
                text: qsTr("副本")
            }

            Tag {
                objectName: "selectedDutyTag"
                visible: step.wizard.dutyIndex > 0
                variant: "ink"
                text: step.wizard.dutyIndex > 0 ? step.wizard.selectedDutySummary() : ""
            }

            AppButton {
                objectName: "changeDutyButton"
                visible: step.wizard.dutyIndex > 0
                variant: "ghost"
                compact: true
                text: qsTr("更换")
                onClicked: {
                    step.wizard.pickDuty(0)
                    searchField.forceActiveFocus()
                }
            }

            Text {
                visible: step.wizard.dutyIndex === 0
                //: Followed by a button that reads 未知副本 ("Unknown duty"): "Nothing chosen; it will be recorded as <Unknown duty>".
                text: qsTr("未选择，将记为")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }

            AppButton {
                objectName: "unknownDutyButton"
                visible: step.wizard.dutyIndex === 0
                variant: "ghost"
                compact: true
                text: qsTr("未知副本")
                onClicked: step.wizard.pickDuty(0)
            }

            Item { Layout.fillWidth: true }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: width >= 300 + columnSpacing + searchField.hintWidth ? 2 : 1
            columnSpacing: 8
            rowSpacing: 8

            SegmentedControl {
                objectName: "partyFilter"
                Layout.preferredWidth: 300
                Layout.minimumWidth: 260
                options: step.wizard.partyOptions
                currentValue: step.wizard.partyFilter
                onActivated: function(value) { step.wizard.partyFilter = value }
            }

            StyledTextField {
                id: searchField

                objectName: "dutySearchField"
                TextMetrics { id: searchHint; font: searchField.font; text: searchField.placeholderText }
                readonly property real hintWidth: Math.ceil(searchHint.advanceWidth) + leftPadding + 12
                Layout.fillWidth: true
                searchField: true
                text: step.wizard.dutyQuery
                placeholderText: qsTr("搜索副本名 / 等级 / 版本，如 “灯塔” “90” “7.2”")
                Accessible.name: qsTr("搜索副本")
                onTextChanged: step.wizard.dutyQuery = text
            }
        }

        // Two choices in one wrapping row (等级区间, 难度): each has one plate that glides
        // from chip to chip, onto the next line too (ChoiceGlide, card 02).
        Item {
            Layout.fillWidth: true
            implicitHeight: filterChips.implicitHeight

            ChoiceGlide {
                id: levelGlide
                objectName: "levelChoiceGlide"
                scope: filterChips
            }

            ChoiceGlide {
                id: difficultyGlide
                objectName: "difficultyChoiceGlide"
                scope: filterChips
            }

            Flow {
                id: filterChips

                width: parent.width
                spacing: 6

                Repeater {
                    model: step.wizard.levelOptions

                    delegate: PickChip {
                        required property var modelData

                        glide: levelGlide
                        objectName: "levelChip_" + (modelData.value || "all")
                        text: modelData.label
                        checked: step.wizard.levelFilter === modelData.value
                        onPicked: step.wizard.levelFilter = modelData.value
                    }
                }

                Item {
                    visible: step.wizard.showDifficultyFilter
                    width: 9
                    height: Theme.eorzea ? 26 : 22

                    Rectangle {
                        anchors.centerIn: parent
                        width: 1
                        height: 16
                        color: Theme.border
                    }
                }

                Repeater {
                    model: step.wizard.showDifficultyFilter ? step.wizard.difficultyOptions : []

                    delegate: PickChip {
                        required property var modelData

                        glide: difficultyGlide
                        objectName: "difficultyChip_" + (modelData.value || "all")
                        text: modelData.label
                        checked: step.wizard.difficultyFilter === modelData.value
                        onPicked: step.wizard.difficultyFilter = modelData.value
                    }
                }
            }
        }

        // 最近打过: one choice in a wrapping row, one plate gliding between the chips.
        Item {
            Layout.fillWidth: true
            implicitHeight: recentChips.implicitHeight
            visible: step.wizard.dutyQuery.trim().length === 0
                     && step.wizard.recentDutyOptions.length > 0

            ChoiceGlide {
                id: recentGlide
                objectName: "recentChoiceGlide"
                scope: recentChips
            }

            Flow {
                id: recentChips

                objectName: "recentDuties"
                width: parent.width
                spacing: 6

                Text {
                    height: Theme.eorzea ? 26 : 22
                    verticalAlignment: Text.AlignVCenter
                    rightPadding: 2
                    text: qsTr("最近打过")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                }

                Repeater {
                    model: step.wizard.recentDutyOptions

                    delegate: PickChip {
                        required property var modelData

                        glide: recentGlide
                        objectName: "recentDuty_" + modelData.content_id
                        text: Theme.dutyChoiceLabel(modelData)
                        checked: step.wizard.dutyIndex === modelData.option_index
                        onPicked: step.wizard.pickDuty(modelData.option_index)
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: dutyList.count === 0 ? 58 : Math.min(210, dutyList.contentHeight + 2)
            radius: Theme.radiusS
            color: Theme.insetBackground
            border.width: 1
            border.color: Theme.eorzea ? Theme.insetBorder : Theme.border
            clip: true

            ListView {
                id: dutyList

                /// Keeps the rows clear of the scroll bar.
                readonly property real gutter: contentHeight > height + 0.5 ? 10 : 0

                objectName: "dutyList"
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: step.wizard.visibleDuties
                // One tab stop. ListView moves its cursor with Up/Down without
                // changing the chosen duty or its gliding plate until activation.
                activeFocusOnTab: count > 0
                Accessible.role: Accessible.List
                Accessible.name: qsTr("副本")
                onActiveFocusChanged: if (activeFocus) {
                    step.showSelection()
                    Theme.revealControl(step.viewport, dutyList)
                }
                function pickRow(index) {
                    const row = step.wizard.visibleDuties[index]
                    if (!row) return
                    currentIndex = index
                    step.wizard.pickDuty(row.option_index)
                }
                Keys.onSpacePressed: pickRow(currentIndex)
                Keys.onReturnPressed: pickRow(currentIndex)
                Keys.onEnterPressed: pickRow(currentIndex)
                ScrollBar.vertical: ScrollBar {
                    policy: dutyList.contentHeight > dutyList.height + 0.5
                            ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                }

                // The chosen row's plate: one plate in the list's content, under the rows,
                // that glides from the row chosen before to the one chosen now, stretching
                // on the way (ChoiceGlide, card 02). Rows find it through their `glide`.
                ChoiceGlide {
                    id: dutyGlide
                    objectName: "dutyChoiceGlide"
                    z: -1
                    scope: dutyList.contentItem
                    radius: 0
                }

                delegate: Rectangle {
                    id: dutyRow

                    required property var modelData
                    required property int index
                    readonly property bool chosen: modelData.option_index === step.wizard.dutyIndex
                    readonly property Item glide: dutyGlide
                    // Share of this row under the gliding plate: its name turns as the plate arrives.
                    readonly property real plateLevel: dutyGlide.coverOf(dutyRow)
                    readonly property bool hasLevel: typeof modelData.duty_level === "number"
                                                     && modelData.duty_level > 0

                    objectName: "dutyRow_" + (modelData.preservesRunDuty ? "run" : modelData.content_id)
                    width: dutyList.width
                    height: Math.max(36, dutyName.implicitHeight + 10)
                    // The chosen plate is dutyGlide's; a row draws only its hover fill.
                    color: rowHover.hovered ? Theme.fill : Theme.clear(Theme.fill)
                    Behavior on color {
                        enabled: Theme.motion
                        ColorAnimation { duration: Theme.motionControl }
                    }

                    Accessible.role: Accessible.RadioButton
                    Accessible.name: Theme.dutyChoiceLabel(modelData)
                    Accessible.checkable: true
                    Accessible.checked: chosen
                    Accessible.onPressAction: dutyList.pickRow(index)

                    // The part of the gliding plate over this row, above its hover fill.
                    ChoiceGlideWindow {
                        glide: dutyGlide
                    }

                    Rectangle {
                        anchors.fill: parent
                        anchors.rightMargin: dutyList.gutter
                        visible: dutyList.activeFocus && dutyRow.ListView.isCurrentItem
                        color: "transparent"
                        border.width: 2
                        border.color: Theme.eorzea ? Theme.gold2 : Theme.accent
                    }

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 1
                        color: Theme.border
                    }

                    // The chosen row's bar grows in from its middle rather than snapping on.
                    Rectangle {
                        visible: scale > 0
                        width: 2
                        height: parent.height
                        color: Theme.eorzea ? Theme.gold : Theme.accent
                        scale: dutyRow.chosen ? 1 : 0
                        Behavior on scale {
                            enabled: Theme.motion
                            NumberAnimation { duration: Theme.motionControl; easing.type: Easing.Bezier; easing.bezierCurve: Theme.curveStandard }
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12 + dutyList.gutter
                        spacing: 12

                        Rectangle {
                            implicitWidth: 20
                            implicitHeight: 20
                            radius: Theme.radiusXs
                            color: Theme.insetBackgroundStrong
                            border.width: 1
                            border.color: Theme.eorzea ? Theme.insetBorder : Theme.border

                            Text {
                                anchors.centerIn: parent
                                textFormat: Text.PlainText
                                text: step.wizard.partyIcon(dutyRow.modelData.party_size)
                                color: Theme.eorzea ? Theme.gold2 : Theme.accent
                                font.family: Theme.figureFamily
                                font.pixelSize: 10
                                font.bold: true
                            }
                        }

                        Text {
                            Layout.fillWidth: true
                            id: dutyName
                            text: Theme.dutyChoiceLabel(dutyRow.modelData)
                            textFormat: Text.PlainText
                            color: Theme.blend(Theme.textPrimary, Theme.eorzea ? Theme.gold2 : Theme.accent,
                                               dutyRow.plateLevel)
                            font.pixelSize: Theme.fs(13)
                            font.weight: Font.DemiBold
                            wrapMode: Text.Wrap
                        }

                        Tag {
                            visible: !!dutyRow.modelData.difficulty
                                     && dutyRow.modelData.difficulty !== "普通"
                            variant: "accent"
                            text: step.wizard.difficultyLabel(dutyRow.modelData.difficulty)
                        }

                        Text {
                            visible: dutyRow.hasLevel
                            textFormat: Text.PlainText
                            text: dutyRow.hasLevel ? qsTr("%1级").arg(dutyRow.modelData.duty_level) : ""
                            color: Theme.textSecondary
                            font.family: Theme.figureFamily
                            font.weight: Theme.figureWeight(false)
                            font.pixelSize: Theme.fs(12)
                        }

                        Text {
                            Layout.preferredWidth: 28
                            horizontalAlignment: Text.AlignRight
                            textFormat: Text.PlainText
                            text: dutyRow.modelData.version || ""
                            color: Theme.textMuted
                            font.family: Theme.figureFamily
                            font.pixelSize: Theme.fs(11)
                        }
                    }

                    HoverHandler {
                        id: rowHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    TapHandler {
                        onTapped: dutyList.pickRow(dutyRow.index)
                    }
                }
            }

            Text {
                objectName: "dutyListEmpty"
                anchors.centerIn: parent
                visible: dutyList.count === 0
                text: qsTr("没有找到副本，试试放宽等级或类型筛选")
                color: Theme.textSecondary
                font.pixelSize: Theme.fs(12)
            }
        }

        RollingNumber {
            objectName: "dutyCount"
            text: qsTr("共 %1 个副本").arg(step.wizard.visibleDuties.length)
            color: Theme.textMuted
            font.pixelSize: Theme.fs(11)
        }
    }

    // ------------------------------------------------------------ 职业 --
    // One choice across several rows (未知 and every 职能's jobs): one plate glides from the
    // job chosen before to the one chosen now, across, down or diagonally, stretching on the
    // way (ChoiceGlide, card 02).
    Item {
        Layout.fillWidth: true
        implicitHeight: jobSection.implicitHeight

        ChoiceGlide {
            id: jobGlide
            objectName: "jobChoiceGlide"
            scope: jobSection
        }

        ColumnLayout {
            id: jobSection

            width: parent.width
            spacing: 10

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                Layout.bottomMargin: 4
                color: Theme.border
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                CardKicker {
                    Layout.fillWidth: false
                    text: qsTr("职业")
                }

                PickChip {
                    objectName: "jobUnknownChip"
                    glide: jobGlide
                    text: qsTr("未知")
                    checked: step.wizard.jobIndex === 0
                    onPicked: step.wizard.pickJob(0)
                }

                Item { Layout.fillWidth: true }
            }

            Repeater {
                model: step.wizard.jobGroups

                delegate: RowLayout {
                    id: jobGroupRow

                    required property var modelData
                    readonly property color roleColor: Theme.token(modelData.token)

                    Layout.fillWidth: true
                    spacing: 14

                    Text {
                        Layout.preferredWidth: 56
                        Layout.maximumWidth: 56
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: 7
                        textFormat: Text.PlainText
                        text: jobGroupRow.modelData.label || jobGroupRow.modelData.role
                        // A group named in another language can be longer than 远程物理.
                        wrapMode: Text.Wrap
                        color: jobGroupRow.roleColor
                        font.pixelSize: Theme.fs(11)
                        font.weight: Font.DemiBold
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 6

                        Repeater {
                            model: jobGroupRow.modelData.jobs

                            delegate: PickSurface {
                                id: jobChip

                                required property var modelData
                                readonly property bool hasIcon: typeof Runtime.jobs !== "undefined"
                                                                && Runtime.jobs.framedIcon(modelData.job_id) !== ""

                                objectName: "jobPick_" + modelData.job_id
                                glide: jobGlide
                                width: jobChipRow.implicitWidth + 14
                                height: 30
                                selected: step.wizard.jobIndex === modelData.option_index
                                accessibleName: modelData.label || modelData.job_name
                                onPicked: step.wizard.pickJob(modelData.option_index)

                                Row {
                                    id: jobChipRow

                                    x: 4
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 7

                                    Item {
                                        width: 22
                                        height: 22

                                        JobIcon {
                                            visible: jobChip.hasIcon
                                            jobId: jobChip.modelData.job_id
                                            size: 22
                                        }

                                        Rectangle {
                                            visible: !jobChip.hasIcon
                                            anchors.fill: parent
                                            radius: Theme.radiusXs
                                            color: jobGroupRow.roleColor

                                            Text {
                                                anchors.centerIn: parent
                                                textFormat: Text.PlainText
                                                text: jobChip.modelData.abbreviation
                                                color: Theme.badgeForeground
                                                font.pixelSize: 9
                                                font.weight: Font.Black
                                            }
                                        }
                                    }

                                    Text {
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: jobChip.modelData.label || jobChip.modelData.job_name
                                        textFormat: Text.PlainText
                                        // Turns as the gliding plate arrives.
                                        color: Theme.blend(Theme.textPrimary, Theme.eorzea ? Theme.gold2 : Theme.accent,
                                                           jobChip.plateLevel)
                                        font.pixelSize: Theme.fs(12)
                                        font.weight: jobChip.selected ? Font.DemiBold : Font.Normal
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
