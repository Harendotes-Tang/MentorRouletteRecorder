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
            } else if (action === "poll" && (result.status === "auth_busy" || result.status === "temporarily_unavailable"
                                             || result.busy)) {
                poll.restart()
            } else if (result.busy) {
                // The Collector was busy and did nothing (ERR_DB_BUSY): the account stays as it was;
                // a sign-in that never started is not shown as running.
                if (action === "sign_in") resetAuthorization()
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
