import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// Selection controls share the import workflow's theme-aware local Lucide tick.
CheckBox {
    id: control
    font.pixelSize: Theme.fs(13)
    // Only job groups use a dash. A partially checked list header still
    // shows an empty box until every entry is selected.
    indicator: SelectionIndicator {
        objectName: "selectionBox"
        checkState: control.checkState === Qt.Checked ? Qt.Checked : Qt.Unchecked
        fillColour: control.enabled ? Theme.accent : Theme.textMuted
        emptyColour: control.down ? Theme.fill : Theme.insetBackground
        x: control.text ? (control.mirrored ? control.width - width - control.rightPadding : control.leftPadding)
                        : control.leftPadding + (control.availableWidth - width) / 2
        y: control.topPadding + (control.availableHeight - height) / 2
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus && control.checked ? Theme.textPrimary
                    : control.visualFocus || control.checked ? Theme.accent : Theme.textSecondary
        opacity: control.enabled ? 1 : 0.6
    }
    contentItem: Text { renderType: Theme.bodyRenderType;
        textFormat: Text.PlainText
        text: control.text
        wrapMode: Text.Wrap
        font: control.font
        color: control.enabled ? Theme.textPrimary : Theme.textMuted
        leftPadding: control.indicator && !control.mirrored ? control.indicator.width + control.spacing : 0
        rightPadding: control.indicator && control.mirrored ? control.indicator.width + control.spacing : 0
        verticalAlignment: Text.AlignVCenter
    }
}
