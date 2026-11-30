pragma ComponentBehavior: Bound
import QtQuick

// Submission and reactions use the same GitHub device grant and saved account.
QtObject {
    id: authorization
    required property var store
    property var account: null
    property string code: ""
    property string resultStatus: ""
    property bool authorizing: false
    property int authGeneration: 0
    property Timer poll: Timer { onTriggered: authorization.auth("poll") }

    function auth(action) {
        if (action !== "poll") {
            ++authGeneration
            resultStatus = ""
        }
        if (action === "sign_in") authorizing = true
        if (action === "sign_out") resetAuthorization()
        const generation = authGeneration
        store.call(action, {}, (result) => {
            if (generation !== authGeneration) return
            if (result.status === "authorizing") {
                code = result.user_code
                poll.interval = result.interval * 1000
                poll.restart()
            } else if (action === "poll" && (result.status === "auth_busy" || result.status === "temporarily_unavailable")) {
                poll.restart()
            } else {
                resetAuthorization()
                if (result.status !== "auth_busy") account = result.account || null
            }
            resultStatus = result.status
            store.report(result)
        })
    }

    function resetAuthorization() {
        authorizing = false
        poll.stop()
        code = ""
    }

    function cancelAuth(showResult) {
        const generation = ++authGeneration
        resetAuthorization()
        store.call("cancel", {}, (result) => {
            if (generation === authGeneration && showResult) store.report(result)
        })
    }
}
