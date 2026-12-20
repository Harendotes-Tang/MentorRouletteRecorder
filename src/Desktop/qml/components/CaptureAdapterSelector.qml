import QtQuick
import MentorRecorder 1.0

StyledComboBox {
    id: control

    required property CaptureAdapterModel adapterModel

    model: control.adapterModel.choices
    textRole: "label"
    valueRole: "adapter_id"

    // ComboBox writes currentIndex before activated and resets it on a model
    // swap. Reapply the selected id after a rescan or a missing row change.
    Binding {
        target: control
        property: "currentIndex"
        value: control.adapterModel.indexOf(Runtime.app.captureAdapterId)
        restoreMode: Binding.RestoreNone
        delayed: true
    }
    onActivated: function(index) {
        if (control.enabled && index >= 0 && index < control.adapterModel.choices.length)
            Runtime.app.captureAdapterId = control.adapterModel.choices[index].adapter_id
    }
}
