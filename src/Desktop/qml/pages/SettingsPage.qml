pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0

// ---------------------------------------------------------------------------
// 设置
//
// A 168 px sub-navigation (通用 / 播报 / 成就 / 数据 / 关于) beside one scrolling
// column of panels at most 760 px wide - the prototype's
// `grid-template-columns:168px minmax(0,760px)`
// (DOC/表单提交后设计/mentor-recorder-ff14.dc.html, data-screen-label="设置").
//
// Every tab is created once and only hidden, so the objectNames the start-up
// self-check and the tests look for (generalSettingsCard, appearanceSettingsCard,
// uiStyleSettingControl, logRetentionField, copyrightCard …) always exist.
// ---------------------------------------------------------------------------
Item {
    id: page

    function tourSteps() {
        function tab(id) {
            return settingsTabs.itemAt(page.tabs.findIndex(entry => entry.id === id))
        }
        return [
            { target: tab("general"),
              title: qsTr("调整外观与启动选项"),
              text: qsTr("在「通用」切换界面语言和外观，调整启动行为和记录设置。") },
            { target: tab("tts"),
              title: qsTr("设置语音播报"),
              text: qsTr("在「播报」选择语音、调整播报内容和模板。") },
            { target: tab("goal"),
              title: qsTr("核对成就目标"),
              text: qsTr("在「成就」核对区服、目标和起始次数。重新填写起始次数前，先查看已记录的进度。") },
            { target: tab("data"),
              title: qsTr("管理记录与备份"),
              text: qsTr("在「数据」管理记录和备份。迁移或批量整理记录前，建议先备份。") },
            { target: tab("about"),
              title: qsTr("查看版本与界面引导"),
              text: qsTr("在「关于」查看软件说明和更新信息。想再看某个页面的用法，随时从这里打开界面引导。") }
        ]
    }

    objectName: "settingsPage"

    Translate { id: contentShift; y: page.tabEntrance.dy }

    signal openBaselineRequested()
    signal openDisclosureRequested()
    signal openPageTourRequested()
    signal openImportRequested()
    signal openReleaseNotesRequested()
    property bool releaseNotesAvailable: false
    property real reservedBottom: 0

    // Remembered for the session: Main.qml creates the page once and only hides
    // it. --settings-tab opens a given tab for a screenshot.
    property string currentTab: (typeof Runtime.forceSettingsTab !== "undefined" && Runtime.forceSettingsTab)
                                ? Runtime.forceSettingsTab : "general"
    readonly property var tabs: [
        { id: "general", label: qsTr("通用"), sub: qsTr("语言 · 启动 · 记录 · 外观") },
        { id: "tts", label: qsTr("播报"), sub: qsTr("语音与模板") },
        { id: "goal", label: qsTr("成就"), sub: qsTr("目标与起始次数") },
        { id: "data", label: qsTr("数据"), sub: qsTr("记录与备份") },
        { id: "about", label: qsTr("关于"), sub: qsTr("版权 · 隐私说明") }
    ]
    readonly property int navWidth: 168
    readonly property int contentMaxWidth: 760

    readonly property Entrance tabEntrance: Entrance {
        active: page.visible && (!page.Window.window || page.Window.window.visible)
        classicOnly: false
        distanceY: 6
    }
    onCurrentTabChanged: if (tabEntrance) tabEntrance.play(0)

    function selectTab(id) {
        if (page.currentTab === id)
            return
        page.currentTab = id
        scroll.contentY = 0
    }

    // 总览成就卡片上的「修改」：成就页，光标放进安装前已完成次数。
    function editBaseline() {
        page.selectTab("goal")
        goalTab.focusBaselineField()
    }

    function openLanguageSettings() {
        page.selectTab("general")
        scroll.contentY = 0
        Qt.callLater(function() { generalTab.focusLanguageControl() })
    }

    function openRegionSettings() {
        page.selectTab("general")
        Qt.callLater(function() {
            scroll.contentY = Math.max(0, Math.min(generalTab.regionSettingsY,
                                                  scroll.contentHeight - scroll.height))
            generalTab.focusRegionControl()
        })
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 20

        PageHeader {
            title: qsTr("设置")
            subtitle: qsTr("记录保存在本机 · 无遥测 · 无云同步")
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 24

            // Card 02 (Day Picker), as in the main sidebar: one plate (NavPlate) glides to
            // the chosen tab. The entries sit in a layout of their own inside a plain item,
            // so the plate is not one of its rows.
            Item {
                Layout.preferredWidth: page.navWidth
                Layout.maximumWidth: page.navWidth
                Layout.alignment: Qt.AlignTop
                implicitHeight: settingsNav.implicitHeight

                NavPlate {
                    objectName: "settingsTabPlate"
                    width: parent.width
                    target: {
                        const row = page.tabs.findIndex(tab => tab.id === page.currentTab)
                        const entry = row >= 0 && row < settingsTabs.count ? settingsTabs.itemAt(row) : null
                        return entry && entry.visible ? entry : null
                    }
                }

                ColumnLayout {
                    id: settingsNav
                    objectName: "settingsNav"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 2

                    Repeater {
                        id: settingsTabs
                        model: page.tabs

                        delegate: NavItem {
                            required property var modelData

                            objectName: "settingsTab_" + modelData.id
                            Layout.fillWidth: true
                            label: modelData.label
                            sub: modelData.sub
                            current: page.currentTab === modelData.id
                            plateExternal: true
                            onClicked: page.selectTab(modelData.id)
                        }
                    }
                }
            }

            Flickable {
                id: scroll

                objectName: "settingsScroll"
                Layout.bottomMargin: Math.max(0, page.reservedBottom)
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: column.implicitHeight
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {
                    policy: scroll.contentHeight > scroll.height ? ScrollBar.AsNeeded
                                                                 : ScrollBar.AlwaysOff
                }

                ColumnLayout {
                    id: column
                    opacity: page.tabEntrance.opacity
                    transform: contentShift

                    width: Math.min(page.contentMaxWidth, scroll.width - Theme.scrollGutter)
                    spacing: 16

                    SettingsGeneralTab {
                        id: generalTab
                        objectName: "settingsGeneralTab"
                        visible: page.currentTab === "general"
                    }
                    SettingsSpeechTab {
                        objectName: "settingsSpeechTab"
                        visible: page.currentTab === "tts"
                        onOpenGeneralRequested: page.selectTab("general")
                    }
                    SettingsGoalTab {
                        id: goalTab

                        objectName: "settingsGoalTab"
                        visible: page.currentTab === "goal"
                        onOpenBaselineRequested: page.openBaselineRequested()
                    }
                    SettingsDataTab {
                        objectName: "settingsDataTab"
                        visible: page.currentTab === "data"
                        onOpenImportRequested: page.openImportRequested()
                    }
                    SettingsAboutTab {
                        objectName: "settingsAboutTab"
                        visible: page.currentTab === "about"
                        onOpenDisclosureRequested: page.openDisclosureRequested()
                        onOpenPageTourRequested: page.openPageTourRequested()
                        releaseNotesAvailable: page.releaseNotesAvailable
                        onOpenReleaseNotesRequested: page.openReleaseNotesRequested()
                    }
                }
            }
        }
    }
}
