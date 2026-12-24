pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MentorRecorder 1.0
import "DutyCommunityMatch.js" as Match
import "DutyCommunityScope.js" as Scope

// The right pane of 副本提醒与导随宏 while submitting: what becomes public, how it is sent,
// under which licence. The player confirms here; nothing opens on top of the list.
// It also withdraws entries this library published (kind "withdraw"): that block goes into the
// same GitHub Issue form, so the paste steps serve both.
ColumnLayout {
    id: pane

    required property var store
    readonly property var service: store.service
    property string kind: "submit"
    readonly property bool withdrawing: kind === "withdraw"
    // Which GitHub form DutyCommunityController.openGitHub opens.
    readonly property string formTarget: withdrawing ? "withdrawal" : "fallback"
    // Withdrawing: the public entries, each as { content }. Submitting: the local rows.
    property var selected: []
    readonly property var authorization: store.authorization
    readonly property var account: authorization.account
    readonly property string code: authorization.code
    property bool posting: false
    // Which of the two submit buttons started the current post (its busy ring).
    property bool postingDirect: false
    // 复制代码 answers with a tick for a moment.
    property bool codeCopied: false
    property int submissionGeneration: 0
    property int reviewGeneration: 0
    readonly property bool authorizing: authorization.authorizing
    property bool showFullText: false
    // The submission is on the clipboard and the GitHub form is open. The pane stays and says
    // where to paste it: going back to the entry left only a footnote, and a player who then
    // copied the macro itself sent that alone, which the workflow rejects (owner, 2026-11-23).
    property string copiedBody: ""
    property int copiedItemCount: 0
    readonly property bool copied: copiedBody.length > 0
    property bool copiedAgain: false
    property var confirmed: ({})
    readonly property var published: store.publicById
    readonly property var sameText: withdrawing ? ({}) : Match.repeats(selected.map(row => row.content), published)
    // The GitHub accounts that published what is being withdrawn: only they can withdraw it.
    readonly property string authors: withdrawing
        ? Array.from(new Set(selected.map(row => "@" + row.content.author.login))).join(qsTr("、")) : ""
    readonly property bool mixedWithdrawalAuthors: withdrawing
        && new Set(selected.map(row => row.content.author.id)).size > 1
    // Decided by the entries that are sent: one left out after a refusal, refused before sending
    // or withdrawn does not hold the rest to CC-BY-SA (review 2026-12-16). An unchanged twin still
    // counts: it is unchanged only under CC-BY-SA.
    readonly property bool requiresShareAlike: selected.some(row => !sameText[row.content.id] && row.upstream
        && row.upstream.id !== row.content.id && row.upstream.license === "CC-BY-SA-4.0"
        && !excluded[row.content.id] && !(published[row.content.id] && published[row.content.id].status === "withdrawn")
        && !problemOf(row, attributedDraft(row)))
    readonly property var licenseChoices: requiresShareAlike ? store.licenseOptions.filter(option => option.value === "CC-BY-SA-4.0")
                                                             : store.licenseOptions
    readonly property string licenseCode: license.currentValue || (licenseChoices.length ? licenseChoices[0].value : "")
    /// What the Collector refused at the last submit, { id: sentence }: each entry named with its
    /// reason (status items_refused). Nothing was sent; the player may go on without them.
    property var refused: ({})
    /// Entries the player chose to leave out after a refusal, { id: true }.
    property var excluded: ({})
    readonly property bool hasRefused: plan.rows.some(row => !!refused[row.content.id])
    readonly property var plan: {
        const result = { rows: [], items: [], bases: {}, reviews: {}, outdated: {}, twins: {}, longSource: {},
                         problems: {}, notices: {} }
        if (withdrawing) return result
        // Entries that stay behind: left out after a refusal, or refused before sending. A link to
        // one of them that the library does not hold already is dropped with it.
        const held = ({})
        for (const candidate of selected)
            if (excluded[candidate.content.id] || problemOf(candidate, attributedDraft(candidate))) held[candidate.content.id] = true
        for (const row of selected) {
            const draft = attributedDraft(row)
            const id = draft.id
            if (excluded[id]) continue
            const current = published[id]
            // A withdrawn entry is never published again under its ID; the workflow refuses it.
            if (current && current.status === "withdrawn") {
                result.twins[id] = { kind: "withdrawn", entry: current }
                continue
            }
            // Retained revisions keep their ID. Only new entries omitted by the batch redirect links.
            draft.links = Array.from(new Set(draft.links.map(link =>
                sameText[link] && !published[link] ? sameText[link].id : link)))
                .filter(link => !held[link] || !!published[link])
            const changes = current ? Match.differences(current, draft, licenseCode) : []
            if (current && changes.length === 0) {
                result.twins[id] = { kind: "unchanged", entry: current }
                continue
            }
            if (sameText[id]) {
                result.twins[id] = { kind: "same_text", entry: sameText[id] }
                continue
            }
            // What the Collector and the publisher refuse for this entry alone, said before the
            // click and left out of the batch (audit 2026-12-02, R2b-1/R2b-2).
            const problem = problemOf(row, draft)
            if (problem) {
                result.problems[id] = problem
                continue
            }
            // Sent, but the publisher takes it only from the account that published it.
            const notice = unverifiedRevision(row, draft)
            if (notice) result.notices[id] = notice
            const base = row.upstream
            if (base && base.id === id) {
                result.bases[id] = base.revision
                if (current && current.revision > base.revision)
                    result.outdated[id] = { adopted: base.revision, current: current.revision }
            } else if (current) {
                result.reviews[id] = { revision: current.revision, changes: changes,
                    key: JSON.stringify([id, current.revision, draft, licenseCode, changes]) }
            }
            // The Collector and the publisher hold 来源 to 240 characters, the attribution included.
            if (draft.source.length > 240) result.longSource[id] = true
            result.rows.push(row)
            result.items.push(draft)
        }
        return result
    }
    readonly property var twins: plan.twins
    readonly property var submittable: plan.rows
    readonly property string reviewContext: JSON.stringify([licenseCode, plan.items, plan.bases, plan.reviews,
                                                            plan.outdated, account ? account.id : null])
    readonly property bool needsReview: Object.keys(plan.reviews).some(id => confirmed[id] !== plan.reviews[id].key)
    readonly property bool hasOutdatedBase: Object.keys(plan.outdated).length > 0
    readonly property bool hasLongSource: Object.keys(plan.longSource).length > 0
    // What the copy button sends: the entries submitted, or the entries withdrawn.
    readonly property int sendCount: withdrawing ? selected.length : submittable.length
    readonly property bool canSubmit: visible && !copied && !posting && !store.refreshing && consent.checked
        && sendCount > 0 && sendCount <= 20 && (withdrawing ? !mixedWithdrawalAuthors
            : !needsReview && !hasOutdatedBase && !hasLongSource && !hasRefused)
    signal finished()
    spacing: 0

    onReviewContextChanged: {
        ++reviewGeneration
        confirmed = ({})
        if (consent) consent.checked = false
    }

    /// nextKind: "submit" (the default) or "withdraw".
    function start(items, nextKind) {
        ++submissionGeneration
        posting = false
        kind = nextKind || "submit"
        selected = items
        confirmed = ({})
        refused = ({})
        excluded = ({})
        consent.checked = false
        license.currentIndex = 0
        showFullText = false
        copiedBody = ""
        copiedAgain = false
    }

    function copyAgain() {
        copiedAgain = service.copy(copiedBody)
        store.note = store.statusText(!copiedAgain ? "copy_failed" : withdrawing ? "withdrawal_prepared" : "prepared")
        if (copiedAgain) copiedAgainTimer.restart()
    }

    function attributedDraft(row) {
        const item = Object.assign({}, row.content)
        const base = row.upstream
        if (base && base.id !== item.id) {
            const origin = "@" + base.author.login + " · " + base.license
                + " · https://github.com/Harendotes-Tang/MentorRecorder-Calibrations/issues/" + base.issue
            if (!item.source.includes(origin)) item.source = item.source ? item.source + " · " + origin : origin
        }
        return item
    }

    /// An installed entry (same ID as the published one, with a publisher) changed here: only the
    /// GitHub account that published it may revise it (docs/duty-community.md, 投稿 3).
    function editedPublishedCopy(row, draft) {
        const base = row.upstream
        return !!base && base.id === draft.id && !!base.author
            && Match.differences(base, draft, base.license).length > 0
    }

    /// Why the library cannot take this entry, or null - checked as the Collector does before it
    /// builds the Issue block (CommunityWorkspace.SubmissionProblems):
    /// - "author": an edited copy of an entry another GitHub account published, while the player
    ///   is signed in to a different account. Signed out the app cannot tell, so the entry is sent
    ///   and the publisher decides (unverifiedRevision says so beside it);
    /// - "lines": a macro of more than 15 lines;
    /// - "characters": a character the library refuses, in a field named in the sentence (an older
    ///   entry may still hold one in a field its edit left alone, or in one the form does not show).
    /// { kind, text, login }.
    function problemOf(row, draft) {
        if (editedPublishedCopy(row, draft) && account && account.id !== row.upstream.author.id) {
            const login = row.upstream.author.login
            return { kind: "author", login: login,
                     text: qsTr("这是 @%1 在共享库发布的条目，只有这个 GitHub 账号能提交它的修改，这一项不投稿。要投稿你改过的版本，请先「另存个人版本」，再投稿另存的那一条。").arg(login) }
        }
        if (draft.type === "macro") {
            const lines = String(draft.body).replace(/\r\n/g, "\n").split("\n").length
            if (lines > 15)
                return { kind: "lines", login: "",
                         text: qsTr("这个宏有 %1 行，共享库最多收 15 行，这一项不投稿。请拆成两个宏后再投稿。").arg(lines) }
        }
        const fields = refusedFields(draft)
        if (fields.length > 0) {
            // A reminder shows no title: the one named here is what an older version stored.
            const names = fields.map(key => key === "title" && draft.type === "reminder" ? qsTr("旧版本保存的标题")
                                                                                         : fieldLabels[key]).join(qsTr("、"))
            return { kind: "characters", login: "",
                     text: qsTr("%1里有看不见的特殊字符，共享库不收，这一项暂不投稿。点「删去看不见的字符」后就能投稿。").arg(names) }
        }
        return null
    }

    /// A signed-out player's edited copy of a published entry: sent, but the publisher takes it
    /// only from that entry's own account. { kind, text, login }, or null.
    function unverifiedRevision(row, draft) {
        if (account || !editedPublishedCopy(row, draft)) return null
        const login = row.upstream.author.login
        return { kind: "unverified_author", login: login,
                 text: qsTr("这是 @%1 在共享库发布的条目，共享库只收下 @%1 本人提交的修改。如果你就是 @%1，请登录这个 GitHub 账号后投稿；如果不是，请先「另存个人版本」，再投稿另存的那一条。").arg(login) }
    }

    /// The fields of \a draft holding a character the library refuses, as the Collector checks
    /// them (CommunityContent.Validate), in the form's order; the form cannot edit 来源 and 标签.
    /// A reminder's title is its body's first sentence (owner, 2026-12-06), so when the body is
    /// named the hidden title is not named as well. A reminder saved here has a title without such
    /// characters (Scope.reminderTitle); one an older version stored is named as that (problemOf),
    /// never as 「标题」, a field its form does not have (audit 2026-12-06, R2b-5).
    function refusedFields(draft) {
        const refused = ["title", "body", "boss", "phase", "role", "game_version", "source", "tags"].filter(key =>
            key === "tags" ? !(draft.tags || []).every(tag => Match.validText(tag, false))
                           : !Match.validText(draft[key], key === "body"))
        return draft.type === "reminder" && refused.includes("body") ? refused.filter(key => key !== "title") : refused
    }

    /// 删去看不见的字符: the entry saved with every character the library refuses taken out of
    /// each field - those the form cannot edit (来源, 标签) included - and the submission started
    /// again with it. A reminder's title is derived from its body again, as at every save of one.
    function removeRefusedCharacters(row) {
        const generation = submissionGeneration
        const content = Object.assign({}, row.content)
        for (const key of ["title", "boss", "phase", "role", "game_version", "source"])
            content[key] = Match.withoutRefused(content[key], false)
        content.body = Match.withoutRefused(content.body, true)
        if (content.type === "reminder")
            content.title = Scope.reminderTitle(content.body)
        content.tags = Array.from(new Set((content.tags || []).map(tag => Match.withoutRefused(tag, false))
                                                          .filter(tag => tag.length > 0)))
        store.call("save", { content: content, revision: row.revision, position: row.position, favorite: row.favorite === true },
                   result => {
            if (result.status !== "saved") { store.report(result); return }
            store.loadLocalThen(() => {
                if (generation !== submissionGeneration || !visible) return
                start(store.batch(pane.keptIds()))
            })
        })
    }

    /// 另存个人版本 from the pane: the copy gets an ID of its own, which the library takes as a new
    /// entry, and the submission starts again with the copy in place of the original.
    function saveAsPersonal(row) {
        const generation = submissionGeneration
        const id = service.newId()
        store.call("fork", { id: row.content.id, local_id: id, revision: row.revision }, result => {
            if (result.status !== "saved") { store.report(result); return }
            store.loadLocalThen(() => {
                if (generation !== submissionGeneration || !visible) return
                start(store.batch(pane.keptIds().map(entry => entry === row.content.id ? id : entry)))
            })
        })
    }

    /// The selection a restart keeps: without the entries the player left out after a refusal,
    /// which start() would otherwise bring back unmarked (review 2026-12-16).
    function keptIds() {
        return selected.map(entry => entry.content.id).filter(id => !excluded[id])
    }

    /// Leaves the entries the Collector refused out of this submission; the rest stays as chosen.
    function leaveOutRefused() {
        excluded = Object.assign({}, excluded, ...Object.keys(refused).map(id => ({ [id]: true })))
        refused = ({})
        consent.checked = false
    }

    function confirmRevision(id, key, checked) {
        const review = plan.reviews[id]
        if (!review || review.key !== key) return
        confirmed = Object.assign({}, confirmed, { [id]: checked ? key : "" })
        consent.checked = false
    }

    /// What each published field is called in the pane's sentences.
    readonly property var fieldLabels: ({
        schema_version: qsTr("格式版本"), id: qsTr("条目 ID"), type: qsTr("类型"),
        content_id: qsTr("副本编号"), region: qsTr("区服"), language: qsTr("语言"),
        title: qsTr("标题"), body: qsTr("正文"), boss: qsTr("BOSS"), phase: qsTr("阶段"),
        role: qsTr("职业"), tags: qsTr("标签"), game_version: qsTr("游戏版本"),
        links: qsTr("关联条目"), source: qsTr("来源"), license: qsTr("许可")
    })

    /// \a type is the entry's kind: a reminder's title is its first sentence and is not shown
    /// (owner, 2026-12-06), so its change is told only when nothing else changed.
    function comparisonText(changes, type) {
        const labels = fieldLabels
        const shown = type === "reminder" && changes.some(change => change.key !== "title")
            ? changes.filter(change => change.key !== "title") : changes
        // A linked entry by its title where it is known; a list as its items.
        const title = id => {
            const row = store.localRows.concat(store.publicRows).find(entry => entry.content.id === id)
            return row ? "「" + store.entryName(row.content) + "」" : id
        }
        // A stored code as the dialog shows it elsewhere: the duty, server, language, type, jobs,
        // version range and licence in words (audit 2026-11-26 RE-6).
        const label = (key, item) => {
            switch (key) {
            case "content_id": return store.dutyLabel({ content_id: Number(item) })
            case "region": return store.regionLabel(item)
            case "language": return store.languageLabel(item)
            case "type": return (store.typeOptions.find(option => option.value === item) || { label: String(item) }).label
            case "role": return store.jobsLabel(item)
            case "game_version": return store.versionLabel(item)
            case "license": return store.licenseLabel(item)
            }
            return typeof item === "string" ? item : String(item)
        }
        const value = (key, item) => Array.isArray(item)
            ? (item.length ? item.map(entry => key === "links" ? title(entry) : String(entry)).join(qsTr("、")) : qsTr("（空）"))
            : item === undefined || item === null || item === "" ? qsTr("（空）") : label(key, item) || qsTr("（空）")
        return shown.map(change => labels[change.key] + "\n− " + value(change.key, change.previous)
                                                     + "\n+ " + value(change.key, change.next)).join("\n\n")
    }

    /// direct: through the signed-in GitHub account (submissions only); otherwise the block is
    /// copied for the browser form.
    function submit(direct) {
        if (!canSubmit || (direct && (!account || withdrawing))) return
        const submission = submissionGeneration
        const review = reviewGeneration
        const isCurrent = () => visible && submission === submissionGeneration
            && review === reviewGeneration && !store.refreshing
        let data = { withdraw: selected.map(row => row.content.id) }
        if (!withdrawing) {
            const bases = Object.assign({}, plan.bases)
            for (const id of Object.keys(plan.reviews)) bases[id] = plan.reviews[id].revision
            data = { items: plan.items, base_revisions: bases, license: licenseCode, consent: consent.checked }
            if (account) data.author_id = account.id
        }
        const count = sendCount
        postingDirect = direct
        posting = true
        store.call(direct ? "submit" : withdrawing ? "prepare_withdrawal" : "prepare_issue", data, (result) => {
            if (submission === submissionGeneration) posting = false
            const current = isCurrent()
            if (result.status === "submitted") {
                store.issueText = String(result.issue)
                store.issueState = ""
                // Created on GitHub: emptied and said even when the library was refreshed, the
                // connection came back or the account changed meanwhile. Left on the form, a second
                // click opened a second Issue (review 2026-12-16). The form closes unless the pane
                // has moved on to another submission.
                store.basket = []
                store.report(result)
                if (submission === submissionGeneration) finished()
                return
            } else if (result.status === "prepared") {
                if (!current) return
                if (!service.copy(result.body)) { store.note = store.statusText("copy_failed"); return }
                copiedItemCount = count
                copiedBody = result.body
                service.openGitHub(formTarget, 0)
                store.basket = []
            } else if (result.status === "items_refused") {
                if (!current) return
                // Each refused entry is named with the Collector's sentence, in the interface
                // language; the rest of the batch stays as it was, and nothing was sent.
                const named = ({})
                for (const item of result.items || [])
                    named[item.id] = Runtime.fmt.collectorText(item.message_ref, String(item.message || ""))
                refused = named
                consent.checked = false
            }
            if (current) store.report(withdrawing && result.status === "prepared" ? { status: "withdrawal_prepared" } : result)
        }, direct ? undefined : () => {
            if (isCurrent()) return true
            if (submission === submissionGeneration) posting = false
            return false
        })
    }

    onVisibleChanged: if (!visible) {
        ++submissionGeneration
        posting = false
        if (authorizing) authorization.cancelAuth(false)
    }
    Timer { id: copiedAgainTimer; interval: 1800; onTriggered: pane.copiedAgain = false }
    Timer { id: codeCopiedTimer; interval: 1600; onTriggered: pane.codeCopied = false }

    // Plain by default: entry titles, 来源 and logins come from players and the public library.
    component Body: Text {
        renderType: Theme.bodyRenderType
        textFormat: Text.PlainText
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        lineHeight: 1.35
        color: Theme.textSecondary
        font.pixelSize: Theme.fs(13)
    }

    ScrollView {
        id: scroller
        Layout.fillWidth: true
        Layout.fillHeight: true
        contentWidth: availableWidth
        clip: true

        ColumnLayout {
            width: scroller.availableWidth - 48
            x: 24
            spacing: 14

            Text {
                objectName: "dutyCommunitySubmissionHeading"
                renderType: Theme.bodyRenderType
                Layout.topMargin: 18
                textFormat: Text.PlainText
                text: pane.withdrawing
                      ? (pane.copied ? qsTr("撤回请求已复制，去浏览器粘贴") : qsTr("从共享库撤回"))
                      : pane.copied ? qsTr("投稿正文已复制，去浏览器粘贴") : qsTr("投稿到共享库")
                color: Theme.textPrimary
                font.pixelSize: Theme.fs(18)
                font.bold: true
            }
            Body {
                text: pane.withdrawing
                      ? (pane.copied
                         ? qsTr("撤回请求（%1 项）已复制到剪贴板，GitHub 表单已在浏览器打开；没看到表单就点下面的「重新打开表单」。")
                               .arg(pane.copiedItemCount)
                         : qsTr("撤回通过 GitHub Issue 提交，处理完成后，这些内容不再出现在共享库里。"))
                      : pane.copied
                      ? qsTr("投稿正文（%1 项）已复制到剪贴板，GitHub 投稿表单已在浏览器打开；没看到表单就点下面的「重新打开表单」。")
                            .arg(pane.copiedItemCount)
                      : qsTr("投稿通过 GitHub Issue 提交，处理完成后，所有人都能在共享库里看到。")
            }

            ColumnLayout {
                visible: !pane.copied
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: pane.selected
                    delegate: InsetBox {
                        id: entry
                        required property var modelData
                        readonly property string draftId: modelData.content.id
                        readonly property var twin: pane.twins[draftId] || null
                        readonly property var review: pane.plan.reviews[draftId] || null
                        readonly property var outdated: pane.plan.outdated[draftId] || null
                        readonly property var problem: pane.plan.problems[draftId] || null
                        readonly property var notice: pane.plan.notices[draftId] || null
                        readonly property string refusal: pane.refused[draftId] || ""
                        readonly property bool leftOut: !!pane.excluded[draftId]
                        // 来源 (with the original author's attribution added) and 标签 become public
                        // too, though the form does not edit them: shown here whenever they hold text.
                        readonly property var draft: pane.attributedDraft(modelData)
                        property string openReviewKey: ""
                        readonly property bool comparing: !!review && openReviewKey === review.key
                        Layout.fillWidth: true
                        implicitHeight: entryColumn.implicitHeight + 16
                        border.width: 1
                        ColumnLayout {
                            id: entryColumn
                            x: 10
                            y: 8
                            width: parent.width - 20
                            spacing: 4
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                ContentTypeTag { type: entry.modelData.content.type }
                                Text {
                                    renderType: Theme.bodyRenderType
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    ElideTip {}
                                    text: pane.store.entryName(entry.modelData.content)
                                    // Left out: told by colour, never by fading the text.
                                    color: entry.twin || entry.problem || entry.leftOut ? Theme.textSecondary : Theme.textPrimary
                                    font.pixelSize: Theme.fs(13)
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    renderType: Theme.bodyRenderType
                                    textFormat: Text.PlainText
                                    text: pane.store.dutyLabel(entry.modelData.content)
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fs(12)
                                }
                            }
                            Text {
                                renderType: Theme.bodyRenderType
                                visible: !!entry.twin
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                text: {
                                    if (!entry.twin) return ""
                                    if (entry.twin.kind === "unchanged") return qsTr("共享库里已有这一项，没有改动，不再投稿")
                                    if (entry.twin.kind === "withdrawn")
                                        return qsTr("这一项已从共享库撤回，不能再用原来的条目投稿；想再公开，请新建一条再投稿")
                                    const other = entry.twin.entry
                                    return pane.published[other.id]
                                        ? qsTr("共享库已有相同内容「%1」（%2），不再投稿").arg(pane.store.entryName(other),
                                                                             other.author.login)
                                        : qsTr("本次投稿的「%1」已有相同正文，此项不再投稿").arg(pane.store.entryName(other))
                                }
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fs(12)
                            }
                            // What the library cannot take: found before sending (problem) or
                            // named by the Collector after the click (refusal). Entry titles come
                            // from the player or the public library, so the sentence stays plain.
                            Body {
                                objectName: "dutyCommunitySubmissionProblem"
                                visible: !entry.twin && (!!entry.problem || !!entry.refusal || entry.leftOut)
                                textFormat: Text.PlainText
                                color: entry.leftOut ? Theme.textSecondary : Theme.red
                                text: entry.leftOut ? qsTr("已不投这一项。")
                                    : entry.refusal || (entry.problem ? entry.problem.text : "")
                            }
                            // Sent, but taken only from the account that published the entry.
                            Body {
                                objectName: "dutyCommunitySubmissionNotice"
                                visible: !entry.twin && !entry.leftOut && !entry.refusal && !!entry.notice
                                textFormat: Text.PlainText
                                color: Theme.orangeText
                                text: entry.notice ? entry.notice.text : ""
                            }
                            AppButton {
                                objectName: "dutyCommunitySaveAsPersonal"
                                visible: !entry.twin && !entry.leftOut
                                         && ((!!entry.problem && entry.problem.kind === "author") || !!entry.notice)
                                compact: true
                                enabled: !pane.posting
                                text: qsTr("另存个人版本")
                                onClicked: pane.saveAsPersonal(entry.modelData)
                            }
                            AppButton {
                                objectName: "dutyCommunityRemoveRefusedCharacters"
                                visible: !entry.twin && !entry.leftOut && !!entry.problem && entry.problem.kind === "characters"
                                compact: true
                                enabled: !pane.posting
                                text: qsTr("删去看不见的字符")
                                onClicked: pane.removeRefusedCharacters(entry.modelData)
                            }
                            Body {
                                objectName: "dutyCommunitySubmissionSource"
                                visible: !pane.withdrawing && !entry.twin && entry.draft.source.length > 0
                                textFormat: Text.PlainText
                                text: qsTr("来源：%1").arg(entry.draft.source)
                            }
                            Body {
                                objectName: "dutyCommunitySubmissionTags"
                                visible: !pane.withdrawing && !entry.twin && entry.draft.tags.length > 0
                                textFormat: Text.PlainText
                                text: qsTr("标签：%1").arg(entry.draft.tags.join(qsTr("、")))
                            }
                            Body {
                                objectName: "dutyCommunityLongSource"
                                visible: !entry.twin && !!pane.plan.longSource[entry.draftId]
                                color: Theme.red
                                text: qsTr("来源加上原作者署名后超过 240 字，共享库收不下，这一项不能投稿。")
                            }
                            Body {
                                objectName: "dutyCommunityOutdatedBase"
                                visible: !!entry.outdated
                                textFormat: Text.PlainText
                                text: entry.outdated
                                    ? qsTr("本地稿件基于第 %1 版，共享库已更新到第 %2 版。请返回条目，核对并应用来源更新后再投稿。")
                                        .arg(entry.outdated.adopted, entry.outdated.current)
                                    : ""
                            }
                            Body {
                                visible: !!entry.review
                                text: entry.review
                                    ? qsTr("此稿件缺少来源修订号。请对比共享库第 %1 版，确认后再投稿。").arg(entry.review.revision)
                                    : ""
                            }
                            AppButton {
                                objectName: "dutyCommunityCompareRevision"
                                visible: !!entry.review
                                compact: true
                                text: entry.comparing ? qsTr("收起对比") : qsTr("对比公共版本与本地稿件")
                                onClicked: entry.openReviewKey = entry.comparing ? "" : entry.review.key
                            }
                            Body {
                                visible: entry.comparing
                                text: qsTr("− 公共版本 / + 本次投稿")
                            }
                            ScrollView {
                                visible: entry.comparing
                                Layout.fillWidth: true
                                Layout.preferredHeight: 156
                                StyledTextArea {
                                    objectName: "dutyCommunityRevisionComparison"
                                    readOnly: true
                                    textFormat: TextEdit.PlainText
                                    wrapMode: TextEdit.Wrap
                                    text: entry.comparing ? pane.comparisonText(entry.review.changes, entry.modelData.content.type) : ""
                                }
                            }
                            SelectionCheckBox {
                                objectName: "dutyCommunityConfirmRevision"
                                visible: !!entry.review
                                enabled: entry.comparing && !pane.posting
                                text: qsTr("确认以此公共版本为基线")
                                checked: !!entry.review && pane.confirmed[entry.draftId] === entry.review.key
                                onToggled: pane.confirmRevision(entry.draftId, entry.review.key, checked)
                            }
                        }
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 9
                Repeater {
                    model: pane.copied ? [
                        qsTr("在浏览器的 GitHub 表单里，点「Community submission」下面的输入框，粘贴（Ctrl+V）。"),
                        pane.withdrawing
                            ? qsTr("粘贴进去的是一段像程序代码的文字，不要删改，用发布这些内容的 GitHub 账号在页面上提交。")
                            : qsTr("粘贴进去的是一大段像程序代码的文字，不要删改，直接在 GitHub 页面上提交。"),
                        qsTr("把生成的 Issue 编号填进底部的「投稿进度」，随时查看处理状态。")
                    ] : pane.withdrawing ? [
                        qsTr("核对下面要撤回的内容并勾选确认。"),
                        qsTr("复制撤回请求，在浏览器打开的 GitHub 表单里粘贴，用发布这些内容的 GitHub 账号提交。"),
                        qsTr("把生成的 Issue 编号填进底部的「投稿进度」，随时查看处理状态。")
                    ] : [
                        qsTr("核对下面会公开的内容，选好许可并勾选确认。"),
                        pane.store.configured
                            ? qsTr("用 GitHub 账号直接提交；或者复制投稿正文，在浏览器打开的 GitHub 表单里粘贴并提交。")
                            : qsTr("复制投稿正文，在浏览器打开的 GitHub 表单里粘贴并提交。"),
                        qsTr("把生成的 Issue 编号填进底部的「投稿进度」，随时查看处理状态。")
                    ]
                    delegate: RowLayout {
                        id: step
                        required property string modelData
                        required property int index
                        Layout.fillWidth: true
                        spacing: 10
                        Rectangle {
                            Layout.alignment: Qt.AlignTop
                            implicitWidth: 22
                            implicitHeight: 22
                            radius: 11
                            color: Theme.accentMuted
                            Text {
                                anchors.centerIn: parent
                                textFormat: Text.PlainText
                                text: String(step.index + 1)
                                color: Theme.accent
                                font.pixelSize: 12
                                font.bold: true
                            }
                        }
                        Text {
                            renderType: Theme.bodyRenderType
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                            text: step.modelData
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fs(13)
                        }
                    }
                }
            }

            InsetBox {
                visible: !pane.copied
                Layout.fillWidth: true
                implicitHeight: publicColumn.implicitHeight + 24
                border.width: 1
                ColumnLayout {
                    id: publicColumn
                    x: 14
                    y: 12
                    width: parent.width - 28
                    spacing: 10

                    Body {
                        objectName: "dutyCommunitySubmissionScope"
                        text: pane.withdrawing
                              ? (pane.sendCount > 20 ? qsTr("一次最多撤回 20 项，请少选几项再撤回。")
                                 : qsTr("撤回后，这 %1 项不再出现在共享库里，别人不能再导入；已经导入的人在本地看到「已撤回」，你本地的条目照常保留。撤回不能取消，正文仍留在公开仓库的历史记录里；以后想再公开，需要新建一条再投稿。")
                                       .arg(pane.sendCount))
                              : pane.submittable.length === 0
                              ? (pane.selected.length > 0 && pane.selected.every(row => (pane.twins[row.content.id] || {}).kind === "withdrawn")
                                 ? qsTr("选中的内容都已从共享库撤回，不能再投稿。")
                                 : pane.selected.some(row => !!pane.plan.problems[row.content.id] || !!pane.excluded[row.content.id])
                                 ? qsTr("选中的内容都不能投稿，原因写在各项下面。")
                                 : qsTr("选中的内容共享库里都已经有了，不需要再投稿。"))
                              : pane.submittable.length > 20 ? qsTr("一次最多投稿 20 项，请少选几项再投稿。")
                              : qsTr("会公开这 %1 项的类型、标题、正文、副本、BOSS / 阶段、职业、游戏版本、区服、语言、标签、来源和关联项，以及所选许可。只投稿你有权分享的文字，避免包含个人信息。")
                                    .arg(pane.submittable.length)
                    }
                    // The Collector refused some entries: nothing was sent. The rest can go
                    // without them.
                    RowLayout {
                        objectName: "dutyCommunityRefusedEntries"
                        visible: !pane.withdrawing && pane.hasRefused
                        Layout.fillWidth: true
                        spacing: 8
                        Body {
                            color: Theme.red
                            textFormat: Text.PlainText
                            text: qsTr("标出的条目共享库收不下，这次什么都没有发出。")
                        }
                        AppButton {
                            objectName: "dutyCommunityLeaveOutRefused"
                            compact: true
                            enabled: !pane.posting
                            text: qsTr("不投这几项，继续投稿")
                            onClicked: pane.leaveOutRefused()
                        }
                    }
                    Body {
                        textFormat: Text.PlainText
                        color: Theme.textPrimary
                        text: pane.mixedWithdrawalAuthors
                              ? qsTr("所选条目由不同的 GitHub 账号发布（%1）。请返回列表，按发布账号分别撤回。").arg(pane.authors)
                              : pane.withdrawing
                              ? qsTr("只有发布时的 GitHub 账号能撤回：%1。用别的账号提交会处理失败。").arg(pane.authors)
                              : pane.account ? qsTr("公开作者：@%1").arg(pane.account.login)
                                             : qsTr("公开作者以提交时登录的 GitHub 账号为准。")
                    }
                    RowLayout {
                        visible: !pane.withdrawing
                        Layout.fillWidth: true
                        spacing: 8
                        Text {
                            renderType: Theme.bodyRenderType
                            text: qsTr("许可")
                            color: Theme.textSecondary
                            font.pixelSize: Theme.fs(12)
                        }
                        StyledComboBox {
                            id: license
                            objectName: "dutyCommunityLicense"
                            Layout.fillWidth: true
                            Layout.maximumWidth: 420
                            enabled: !pane.posting
                            keepsRowAcrossLanguages: true
                            textRole: "label"
                            valueRole: "value"
                            model: pane.licenseChoices
                        }
                        AppButton {
                            compact: true
                            variant: "ghost"
                            text: pane.showFullText ? qsTr("收起全文") : qsTr("查看将公开的全文")
                            onClicked: pane.showFullText = !pane.showFullText
                        }
                    }
                    Body {
                        objectName: "dutyCommunityLicenseDetail"
                        visible: !pane.withdrawing
                        text: {
                            const choice = pane.licenseChoices[Math.max(0, license.currentIndex)]
                            const detail = choice ? choice.detail : ""
                            return pane.requiresShareAlike
                                ? detail + qsTr("改编的来源要求改过的版本按同样的规则公开，所以只能选这一项。") : detail
                        }
                    }
                    ScrollView {
                        visible: pane.showFullText && !pane.withdrawing
                        Layout.fillWidth: true
                        Layout.preferredHeight: 190
                        StyledTextArea {
                            readOnly: true
                            textFormat: TextEdit.PlainText
                            font.family: Theme.monoFamily
                            text: pane.showFullText
                                  ? pane.plan.items.map(item => JSON.stringify(item, null, 2)).join("\n\n") : ""
                        }
                    }
                    SelectionCheckBox {
                        id: consent
                        objectName: "dutyCommunityConsent"
                        text: pane.withdrawing ? qsTr("我确认撤回这 %1 项，撤回后不能取消。").arg(pane.sendCount)
                                               : qsTr("我确认来源，并同意按所选许可公开发布。")
                        enabled: !pane.posting && (pane.withdrawing ? !pane.mixedWithdrawalAuthors
                            : !pane.needsReview && !pane.hasOutdatedBase && !pane.hasRefused)
                    }
                }
            }

            // Without a GitHub App (no shipped build has one) the browser route is all there is:
            // no sign-in, and nothing that suggests one could be set up.
            Body {
                id: refreshNote
                visible: !pane.copied && pane.store.refreshing
                text: pane.store.statusText("refreshing")
                leftPadding: refreshBusy.width + 6
                BusyMark {
                    id: refreshBusy
                    objectName: "dutyCommunitySubmissionRefreshBusy"
                    visible: refreshNote.visible
                    y: Math.round((refreshNote.height / Math.max(1, refreshNote.lineCount) - height) / 2)
                }
            }
            // The clipboard holds one text: copying the macro, or anything else, before pasting
            // replaces the submission.
            Rectangle {
                objectName: "dutyCommunityPasteWarning"
                visible: pane.copied
                Layout.fillWidth: true
                Layout.bottomMargin: 18
                implicitHeight: warning.implicitHeight + 24
                radius: Theme.radiusM
                color: Theme.orangeBackground
                border.width: 1
                border.color: Theme.orange
                Body {
                    id: warning
                    x: 14
                    y: 12
                    width: parent.width - 28
                    color: Theme.textPrimary
                    text: pane.withdrawing
                          ? qsTr("粘贴之前不要再复制别的内容。剪贴板只留最后复制的一段，撤回请求被换掉后，GitHub 会因为找不到完整的请求而处理失败。已经复制过别的，就点「再次复制撤回请求」。")
                          : qsTr("粘贴之前不要再复制别的内容，宏也不用单独复制。剪贴板只留最后复制的一段，投稿正文被换掉后，GitHub 会因为找不到完整的投稿而处理失败。已经复制过别的，就点「再次复制投稿正文」。")
                }
            }
            Flow {
                Layout.fillWidth: true
                Layout.bottomMargin: 18
                spacing: 6
                visible: pane.store.configured && !pane.copied && !pane.withdrawing
                AppButton { compact: true; visible: !pane.account && !pane.authorizing; text: qsTr("GitHub 账号"); onClicked: pane.authorization.auth("account") }
                AppButton { compact: true; visible: !pane.account && !pane.authorizing; text: qsTr("开始设备授权"); onClicked: pane.authorization.auth("sign_in") }
                AppButton { compact: true; visible: !!pane.code; text: qsTr("打开 GitHub 授权"); onClicked: pane.service.openGitHub("device", 0) }
                AppButton {
                    compact: true
                    visible: !!pane.code
                    iconName: pane.codeCopied ? "check" : "copy"
                    text: qsTr("复制代码 %1").arg(pane.code)
                    onClicked: {
                        pane.codeCopied = pane.service.copy(pane.code) !== false
                        if (pane.codeCopied) codeCopiedTimer.restart()
                    }
                }
                AppButton { compact: true; visible: pane.authorizing; text: qsTr("取消授权"); onClicked: pane.authorization.cancelAuth(true) }
                AppButton { compact: true; visible: !!pane.account; text: qsTr("退出 GitHub"); onClicked: pane.authorization.auth("sign_out") }
            }
        }
    }

    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }
    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 24
        Layout.rightMargin: 24
        Layout.topMargin: 12
        Layout.bottomMargin: 12
        spacing: 8
        AppButton {
            objectName: "dutyCommunityCopyAgain"
            visible: pane.copied
            variant: "primary"
            iconName: pane.copiedAgain ? "check" : "copy"
            text: pane.copiedAgain ? qsTr("已复制") : pane.withdrawing ? qsTr("再次复制撤回请求") : qsTr("再次复制投稿正文")
            onClicked: pane.copyAgain()
        }
        AppButton {
            visible: pane.copied
            iconName: "external-link"
            iconAfterText: true
            text: qsTr("重新打开表单")
            onClicked: pane.service.openGitHub(pane.formTarget, 0)
        }
        AppButton {
            objectName: "dutyCommunitySubmissionDone"
            visible: pane.copied
            text: qsTr("完成")
            onClicked: { pane.copiedBody = ""; pane.finished() }
        }
        AppButton {
            objectName: "dutyCommunitySubmitNative"
            visible: pane.store.configured && !pane.copied && !pane.withdrawing
            variant: "primary"
            text: qsTr("用 GitHub 账号提交（%1 项）").arg(pane.submittable.length)
            enabled: pane.canSubmit && !!pane.account
            busy: pane.posting && pane.postingDirect
            onClicked: pane.submit(true)
        }
        AppButton {
            objectName: "dutyCommunitySubmitBrowser"
            visible: !pane.copied
            variant: pane.store.configured && !pane.withdrawing ? "secondary" : "primary"
            iconName: "external-link"
            iconAfterText: true
            text: pane.withdrawing ? qsTr("点此复制撤回请求（%1 项）并粘贴到 GitHub 当中").arg(pane.sendCount)
                                   : qsTr("点此复制（%1 项）并粘贴到 GitHub 当中").arg(pane.submittable.length)
            enabled: pane.canSubmit
            busy: pane.posting && !pane.postingDirect
            onClicked: pane.submit(false)
        }
        AppButton {
            objectName: "dutyCommunitySubmissionCancel"
            visible: !pane.copied
            enabled: !pane.posting
            text: qsTr("取消")
            onClicked: pane.finished()
        }
        Item { Layout.fillWidth: true }
    }
}
