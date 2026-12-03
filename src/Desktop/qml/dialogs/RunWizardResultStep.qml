pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import MentorRecorder 1.0

// Step 1 of the record wizard (EditRunDialog): 结果, whether it counts towards
// the achievement, and what saving will do to the progress.
//
// Only the view lives here; the state is the dialog's (`wizard`).
ColumnLayout {
    id: step

    required property var wizard

    spacing: 14

    // The result cards are one choice laid out in rows: one plate glides between them,
    // across, down or diagonally, stretching on the way (ChoiceGlide, card 02).
    Item {
        Layout.fillWidth: true
        implicitHeight: resultGrid.implicitHeight

        ChoiceGlide {
            id: resultGlide
            objectName: "resultChoiceGlide"
            scope: resultGrid
        }

        GridLayout {
            id: resultGrid

            width: parent.width
            columns: width < 480 ? 2 : 3
            columnSpacing: 10
            rowSpacing: 10

            Repeater {
                model: step.wizard.resultOptions

                delegate: PickSurface {
                    id: resultCard

                    required property var modelData

                    objectName: "resultPick_" + modelData.value
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredWidth: 1
                    implicitHeight: resultCardColumn.implicitHeight + 26
                    glide: resultGlide
                    selected: step.wizard.resultCode === modelData.value
                    accessibleName: qsTr("%1，%2").arg(modelData.label).arg(modelData.desc)
                    onPicked: step.wizard.pickResult(modelData.value)

                    ColumnLayout {
                        id: resultCardColumn

                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        anchors.topMargin: 14
                        spacing: 6

                        RowLayout {
                            spacing: 8
                            Rectangle {
                                implicitWidth: 10
                                implicitHeight: 10
                                radius: 5
                                color: Theme.token(Runtime.fmt.resultColorToken(resultCard.modelData.value))
                            }
                            Text {
                                textFormat: Text.PlainText
                                text: resultCard.modelData.label
                                color: Theme.textPrimary
                                font.pixelSize: Theme.fs(14)
                                font.bold: true
                            }
                        }

                        Text {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: resultCard.modelData.desc
                            color: Theme.textSecondary
                            font.pixelSize: Theme.fs(12)
                            wrapMode: Text.WordWrap
                        }

                        // The raw result token is maintainer material.
                        Text {
                            visible: Runtime.app.maintainerToolsVisible === true
                            textFormat: Text.PlainText
                            text: resultCard.modelData.value
                            color: Theme.textMuted
                            font.family: Theme.monoFamily
                            font.pixelSize: 10
                        }
                    }
                }
            }
        }
    }

    // 进入方式 (docs/ui-design.md §5): three chips for the three states of
    // $defs/Run.joined_in_progress, "not known" included, so a player can say so on purpose.
    RowLayout {
        Layout.fillWidth: true
        spacing: 8

        Text {
            text: qsTr("进入方式")
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
        }

        // One choice in a row: one plate glides from chip to chip (ChoiceGlide, card 02).
        Item {
            implicitWidth: entryChips.implicitWidth
            implicitHeight: entryChips.implicitHeight

            ChoiceGlide {
                id: entryGlide
                objectName: "entryChoiceGlide"
                scope: entryChips
            }

            Row {
                id: entryChips
                spacing: 8

                Repeater {
                    model: step.wizard.entryOptions

                    delegate: PickChip {
                        required property var modelData
                        glide: entryGlide
                        objectName: "entryPick_" + (modelData.value === null ? "unknown"
                                                    : (modelData.value ? "joined" : "fresh"))
                        text: modelData.label
                        checked: step.wizard.joinedInProgress === modelData.value
                        Accessible.name: qsTr("%1，%2").arg(modelData.label).arg(modelData.desc)
                        onPicked: step.wizard.joinedInProgress = modelData.value
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: step.wizard.joinedInProgress === null ? step.wizard.entryOptions[0].desc
                  : (step.wizard.joinedInProgress ? step.wizard.entryOptions[2].desc
                                                  : step.wizard.entryOptions[1].desc)
            color: Theme.textMuted
            font.pixelSize: Theme.fs(11)
            elide: Text.ElideRight
            ElideTip {}
        }
    }

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: goalRow.implicitHeight + 24
        radius: Theme.radiusS
        color: Theme.insetBackground
        border.width: 1
        border.color: Theme.eorzea ? Theme.insetBorder : Theme.border

        RowLayout {
            id: goalRow

            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 14
            anchors.rightMargin: 14
            spacing: 12

            ToggleSwitch {
                objectName: "goalToggle"
                checked: step.wizard.contributesToGoal
                enabled: step.wizard.resultCode === "COMPLETED"
                accessibleName: qsTr("计入导随成就进度")
                onToggled: function(value) { step.wizard.contributesToGoal = value }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Text {
                    Layout.fillWidth: true
                    text: qsTr("计入导随成就进度")
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fs(13)
                    font.weight: Font.DemiBold
                    wrapMode: Text.WordWrap
                }
                Text {
                    objectName: "goalToggleCaption"
                    Layout.fillWidth: true
                    // A record of no character counts for nobody until it is assigned (audit
                    // 2026-11-20 L1-1, the same rule as the progress preview).
                    textFormat: Text.PlainText
                    text: step.wizard.unassignedRecord
                          ? qsTr("这条记录还没有分配角色，分配给角色后才计入该角色的进度。\n关闭后不增加成就进度，仍计入次数、通关率等统计。")
                          : qsTr("这里只补录指导者任务。\n关闭后不增加成就进度，仍计入次数、通关率等统计。")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fs(12)
                    wrapMode: Text.WordWrap
                }
            }

            Text {
                objectName: "progressPreview"
                Layout.maximumWidth: 200
                textFormat: Text.PlainText
                text: step.wizard.progressTitle
                color: step.wizard.progressDelta > 0 ? Theme.green : Theme.headingColor
                font.pixelSize: Theme.fs(14)
                font.bold: true
                horizontalAlignment: Text.AlignRight
                wrapMode: Text.WordWrap
                Accessible.role: Accessible.StaticText
                Accessible.name: text
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 10

        Text {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: step.wizard.progressExplanation
            color: Theme.textSecondary
            font.pixelSize: Theme.fs(12)
            wrapMode: Text.WordWrap
        }

        AppButton {
            objectName: "markCompletedButton"
            visible: step.wizard.resultCode !== "COMPLETED" || !step.wizard.contributesToGoal
            compact: true
            text: step.wizard.unassignedRecord ? qsTr("已通关") : qsTr("已通关，计入进度")
            onClicked: step.wizard.markCompleted()
        }
    }
}
