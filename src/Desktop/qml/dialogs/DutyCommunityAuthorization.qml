pragma ComponentBehavior: Bound
import QtQuick

// Submission and reactions use the same GitHub device grant and saved account.
QtObject {
    id: authorization
    required property var store
    property var account: null
    property string code: ""
    property string resultStatus: ""
    /// The Collector's sentence for a resultStatus of transport_error, which no status text names.
    property string resultMessage: ""
    property bool authorizing: false
    property int authGeneration: 0
    property Timer poll: Timer { onTriggered: authorization.auth("poll") }
    // Until when (Date.now()) a poll that was put off is asked again: a device code lives at most
    // 30 minutes - the Collector clamps GitHub's expires_in to 1800 s (CommunityGithub) - and the
    // grant's answer does not say how long this one has. 0 while no grant began here: a poll then
    // is asked again as before.
    property double grantDeadline: 0
    readonly property int grantLifetimeMs: 1800 * 1000

    /// A failed request the Collector did nothing about and may well answer if asked again: it was
    /// busy (ERR_DB_BUSY), or the request or its answer was lost on the way. A refusal of its own
    /// (ERR_INTERNAL, ERR_BAD_REQUEST …) is not: asked again, it would only be refused again.
    function putOff(result) {
        return result.status === "transport_error"
            && (!!result.busy || !!result.put_off
            || ["ERR_TIMEOUT", "ERR_PIPE_CLOSED", "ERR_DISCONNECTED"].includes(result.code))
    }

    function auth(action) {
        if (action !== "poll") {
            ++authGeneration
            resultStatus = ""
            resultMessage = ""
        }
        if (action === "sign_in") authorizing = true
        if (action === "sign_out") resetAuthorization()
        const generation = authGeneration
        store.call(action, {}, (result) => {
            if (generation !== authGeneration) return
            if (result.status === "authorizing") {
                code = result.user_code
                if (action !== "poll" || grantDeadline === 0)
                    grantDeadline = Date.now() + grantLifetimeMs
                poll.interval = result.interval * 1000
                poll.restart()
            } else if (action === "poll" && (result.status === "auth_busy" || result.status === "temporarily_unavailable"
                                             || (putOff(result) && (grantDeadline === 0 || Date.now() < grantDeadline)))) {
                poll.restart()
                // Asked again: the code and what to do with it stay on screen, not a failure
                // that has not ended anything (review 2026-12-16).
                if (result.status === "transport_error") return
            } else if (result.status === "transport_error") {
                // A failure says nothing about the account: it stays as it was, and 退出 with it -
                // the Collector may still hold the token (review 2026-12-14, #31). A grant that cannot
                // be asked about again (a refusal, or past the code's lifetime) stops, and a sign-in
                // that never started is not shown as running.
                if (action === "sign_in" || action === "poll") resetAuthorization()
            } else {
                resetAuthorization()
                if (result.status !== "auth_busy") account = result.account || null
            }
            resultMessage = result.status === "transport_error" ? (result.message || "") : ""
            resultStatus = result.status
            store.report(result)
        })
    }

    function resetAuthorization() {
        authorizing = false
        poll.stop()
        code = ""
        grantDeadline = 0
    }

    function cancelAuth(showResult) {
        const generation = ++authGeneration
        resetAuthorization()
        store.call("cancel", {}, (result) => {
            if (generation === authGeneration && showResult) store.report(result)
        })
    }
}
