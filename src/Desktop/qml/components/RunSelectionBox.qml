import QtQuick
import MentorRecorder 1.0

// Page and row actions must address the same completed query.
SelectionCheckBox {
    required property var runs
    property bool busy: false

    enabled: !busy && !!runs && !runs.loading && runs.loadError.length === 0 && runs.total > 0
}
