import QtQuick
import MentorRecorder 1.0

// All period statistics share this range; achievement and live modules stay cumulative/live.
SegmentedControl {
    id: root

    required property var controller
    objectName: "floatingAttemptPeriods"
    compact: true
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("统计时间范围")
    options: controller.attemptPeriodOptions.map(period => ({
        value: period.key,
        label: period.title,
        objectName: "floatingAttemptPeriod_" + period.key
    }))
    currentValue: controller.attemptPeriod
    onActivated: value => root.controller.attemptPeriod = value
}
