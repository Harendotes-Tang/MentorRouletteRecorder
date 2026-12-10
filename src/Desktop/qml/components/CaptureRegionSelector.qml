import QtQuick
import MentorRecorder 1.0

// Both ordinary settings and metadata evidence use the Collector's existing
// override. Selection alone never starts a capture or an evidence session.
StyledComboBox {
    id: control

    property bool interactionAllowed: true
    readonly property var regionChoices: [
        { value: null, label: qsTr("自动识别") },
        { value: "CN", label: qsTr("国服 CN") },
        { value: "TC", label: qsTr("繁中服 TC") },
        { value: "GLOBAL", label: qsTr("国际服 GLOBAL") }
    ]

    function regionIndex(value) {
        const selectedValue = value === undefined ? null : value
        for (let index = 0; index < control.regionChoices.length; ++index) {
            if (control.regionChoices[index].value === selectedValue)
                return index
        }
        return 0
    }

    model: control.regionChoices
    textRole: "label"
    valueRole: "value"
    keepsRowAcrossLanguages: false
    enabled: Runtime.app.captureSettingsSupported && Runtime.app.captureSettingsLoaded
             && control.interactionAllowed
    Binding {
        target: control
        property: "currentIndex"
        value: control.regionIndex(Runtime.app.captureSettings.region_override)
        restoreMode: Binding.RestoreNone
    }
    onActivated: function(index) {
        if (index >= 0 && index < control.regionChoices.length)
            Runtime.app.updateCaptureSetting("region_override", control.regionChoices[index].value)
    }
    Accessible.name: qsTr("游戏区服")
    Accessible.description: qsTr("优先按游戏程序文件识别区服，其次看安装路径。仍无法识别时可手动选择。")
}
