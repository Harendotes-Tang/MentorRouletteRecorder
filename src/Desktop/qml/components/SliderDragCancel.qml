import QtQuick
import QtQuick.Controls

// How every slider that writes its setting live while it is dragged gives a drag up:
// Esc while the handle is held, the window losing the focus, or the slider being hidden
// while held (a panel closed around it) lets go of the pointer and puts the setting
// back to what it was at the press. Used by SliderRow (UI 缩放, 语速, 音量) and the
// float's 背景不透明度. Declare it inside the slider:
//     SliderDragCancel { slider: theSlider; value: setting; onRestore: function(start) { setting = start } }
// The slider's `enabled` is switched off and on to release the pointer, so it must not
// be bound. While the handle is held this Esc is the window's only enabled Esc shortcut:
// a host whose own Esc shortcut is enabled meanwhile must yield (`held`), or Qt treats
// the two as ambiguous and neither runs.
Item {
    id: cancel

    required property Slider slider
    /// The setting as it stands; taken as the start value when the handle is pressed.
    property real value: 0
    /// The handle is held: a drag is under way.
    readonly property bool held: slider.pressed
    /// The drag was given up after the setting had moved: write \a start back.
    signal restore(real start)

    property real pressedFrom: 0
    function giveBack() {
        if (pressedFrom !== value)
            restore(pressedFrom)
    }
    function abandon() {
        if (!slider.pressed)
            return
        slider.enabled = false
        slider.enabled = true
        giveBack()
    }
    Connections {
        target: cancel.slider
        function onPressedChanged() {
            if (cancel.slider.pressed)
                cancel.pressedFrom = cancel.value
            // Hiding an item, or the window losing the activation, lets go of its pointer
            // before visibleChanged / activeChanged is emitted, so a press that ends on a
            // hidden slider or in an inactive window was not a release.
            else if (!cancel.slider.visible || cancel.windowLost())
                cancel.giveBack()
        }
    }
    Shortcut {
        sequence: "Esc"
        enabled: cancel.held
        onActivated: cancel.abandon()
    }
    // Read when it is needed rather than through the binding below, which may not have
    // been updated yet when the pointer is let go.
    function windowLost() {
        return !!cancel.Window.window && !cancel.Window.window.active
    }
    readonly property bool windowActive: !Window.window || Window.window.active
    onWindowActiveChanged: if (!windowActive) cancel.abandon()
}
