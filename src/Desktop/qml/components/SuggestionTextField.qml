import QtQuick
import QtQuick.Controls
import MentorRecorder 1.0

// The field keeps the keyboard while its popup shows suggestions. The owning
// editor supplies the candidates and decides how accepting one changes the record.
StyledTextField {
    id: field

    property Popup suggestionPopup: null
    property var suggestions: []
    property int suggestionIndex: 0
    signal suggestionAccepted(int index)

    // Focus alone can show candidates, but only typing or navigating may
    // make Tab replace the current value.
    function refreshSuggestions(preselect = true) {
        suggestionIndex = preselect ? 0 : -1
        if (!suggestionPopup) return
        if (activeFocus && !preeditText.length && suggestions.length) suggestionPopup.open()
        else suggestionPopup.close()
    }

    onPreeditTextChanged: if (suggestionPopup && preeditText.length) suggestionPopup.close()
    onActiveFocusChanged: if (suggestionPopup && !activeFocus) suggestionPopup.close()
    // Forward only the open panel's Tab. Otherwise StyledTextField owns Tab,
    // including normal traversal and its optional example-text shortcut.
    Keys.forwardTo: [panelKeys]
    Item {
        id: panelKeys
        visible: !!field.suggestionPopup && field.suggestionPopup.visible
        Keys.onTabPressed: function(event) {
            event.accepted = field.suggestionIndex >= 0 && field.suggestionIndex < field.suggestions.length
                && !field.preeditText.length && event.modifiers === Qt.NoModifier
            if (event.accepted) field.suggestionAccepted(field.suggestionIndex)
        }
    }
    Keys.onPressed: function(event) {
        if (!suggestionPopup || preeditText.length || event.modifiers !== Qt.NoModifier) return
        if (event.key === Qt.Key_Escape && suggestionPopup.visible) {
            suggestionPopup.close()
            event.accepted = true
        } else if ((event.key === Qt.Key_Down || event.key === Qt.Key_Up) && suggestions.length) {
            const down = event.key === Qt.Key_Down
            if (!suggestionPopup.visible) refreshSuggestions(false)
            if (suggestionIndex < 0) suggestionIndex = down ? 0 : suggestions.length - 1
            else suggestionIndex = (suggestionIndex + (down ? 1 : -1) + suggestions.length) % suggestions.length
            event.accepted = true
        }
    }
}
