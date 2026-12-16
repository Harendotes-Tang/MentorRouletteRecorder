import QtQuick.Window 6.8

// The window of the result popup (dialogs/ResultPopupContent.qml): a
// frameless tool window beside the statistics float - to its left when there
// is room, else to its right, top edges level - or, with the float closed,
// near the screen's top-right corner. It is sized by the editor it hosts.
Window {
    id: reminder
    objectName: "recoveryReminderWindow"
    property var editor: null
    property var overlayWindow: null
    transientParent: null
    visible: false
    color: "transparent"
    title: qsTr("导随记录器 · 本次记录待处理")
    flags: Qt.Tool | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint
    width: editor ? editor.width : 320
    height: editor ? Math.min(editor.implicitHeight, reminder.workHeight(Screen.height) - 64) : 300
    minimumWidth: 320
    // The work area, not the whole screen: a taskbar covers the bottom of a screen, and a
    // frameless window under it cannot be dragged back (review 2026-12-16). Qt Quick names
    // the work area of the desktop only, so a screen's own size caps it, as
    // RecordingWarningWindow's fallback does.
    function workWidth(screenWidth) { return Math.min(screenWidth, Screen.desktopAvailableWidth) }
    function workHeight(screenHeight) { return Math.min(screenHeight, Screen.desktopAvailableHeight) }
    function prepare(manual) {
        const gap = 12
        // The float's screen, when it is up: the popup goes beside it, not onto
        // whichever screen this window was on last time.
        const target = overlayWindow && overlayWindow.visible && overlayWindow.screen ? overlayWindow.screen : reminder.screen
        if (target && reminder.screen !== target) reminder.screen = target
        const screenLeft = target ? target.virtualX : Screen.virtualX
        const screenTop = target ? target.virtualY : Screen.virtualY
        const screenRight = screenLeft + workWidth(target ? target.width : Screen.width)
        const screenBottom = screenTop + workHeight(target ? target.height : Screen.height)
        // The editor's own width, not its current one: it is sized by this window.
        width = Math.min(editor && editor.dialogWidth ? editor.dialogWidth : 320, Screen.width - 32)
        let targetX
        let targetY
        if (overlayWindow && overlayWindow.visible) {
            targetX = overlayWindow.x - gap - width
            if (targetX < screenLeft + 8) targetX = overlayWindow.x + overlayWindow.width + gap
            targetY = overlayWindow.y
        } else {
            targetX = screenRight - 24 - width
            targetY = screenTop + 176
        }
        x = Math.max(screenLeft + 8, Math.min(screenRight - width - 8, targetX))
        y = Math.max(screenTop + 8, Math.min(screenBottom - height - 8, targetY))
        show()
        if (manual) requestActivate()
    }
    /// The editor grows after prepare(): an answer brings the note row, and the
    /// note field grows while writing. Its bottom, with 完成, stays in the
    /// work area of the screen the window is on, as RecordingWarningWindow's does (audit
    /// 2026-11-03 K1-6); a window that fits is left where it is.
    function keepOnScreen() {
        const screenTop = reminder.screen ? reminder.screen.virtualY : Screen.virtualY
        const screenBottom = screenTop + workHeight(reminder.screen ? reminder.screen.height : Screen.height)
        const fitted = Math.max(screenTop + 8, Math.min(screenBottom - height - 8, y))
        if (fitted !== y) y = fitted
    }
    onHeightChanged: if (visible) keepOnScreen()
    Connections {
        target: reminder
        function onClosing(event) {
            event.accepted = false
            if (reminder.editor && !reminder.editor.busy) reminder.editor.defer()
        }
    }
}
