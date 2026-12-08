.pragma library
.import "DutyCommunityMatch.js" as Match

// Pure rules of the 副本提醒与导随宏 list (Design artifact, 条目很多时): how a hand-written
// BOSS / 阶段 falls into a group, and how a search hit is marked. No interface text here: the
// dialog turns a phase code into words of the interface language.

// BOSS / 阶段 is free text and one meaning has many spellings, so entries are grouped by what
// the text means: BOSS 2 = 2 号 BOSS = 老二 = Boss 2 = 2ボス. `code` names the meaning (with
// `n` for a numbered one); a spelling that is not recognised keeps its own group (`code`
// "raw", shown as written) and an empty one is "none". `order` puts the groups in the order of
// a run: 开场, 全程, unnumbered 道中, then each numbered 道中 immediately before its BOSS,
// followed by 尾王, the phases, 转场, unrecognised ones, 结束 and 未标.
var phaseCache = Object.create(null)
function bossOrder(number) { return 29 + 2 * number }

function phase(raw) {
    var text = String(raw === undefined || raw === null ? "" : raw).trim()
    var known = phaseCache[text]
    if (known) return known
    var t = text.toLowerCase().replace(/[\s·・\-_]+/g, "")
    var digits = ({ "一": 1, "二": 2, "三": 3, "四": 4, "五": 5 })
    var m, out, number
    if (!t) out = { key: "none", order: 900, code: "none", n: 0, raw: "" }
    else if (/^(开场|開場|开幕|開幕|进本|進本|開始|opening|pull|start)$/.test(t)) out = { key: "open", order: 10, code: "open", n: 0, raw: text }
    else if (/^(全程|全体|全體|全般|wholefight)$/.test(t)) out = { key: "all", order: 15, code: "all", n: 0, raw: text }
    else if ((m = /^(?:道中(?:小怪|雑魚)?|小怪|雑魚|trash)([1-9一二三四五])?$/.exec(t))) {
        number = digits[m[1]] || Number(m[1] || 0)
        out = { key: number ? "trash" + number : "trash", order: number ? bossOrder(number) - 1 : 20,
                code: "trash", n: number, raw: text }
    } else if (/^(尾王|最终boss|最終boss|ラスボス|finalboss|lastboss)$/.test(t)) out = { key: "last", order: 60, code: "last", n: 0, raw: text }
    else if ((m = /^(?:boss|ボス)([1-9])$/.exec(t)) || (m = /^([1-9])(?:号boss|號boss|boss|ボス|王)$/.exec(t))
             || (m = /^老([一二三四五])$/.exec(t))) {
        number = digits[m[1]] || Number(m[1])
        out = { key: "b" + number, order: bossOrder(number), code: "boss", n: number, raw: text }
    } else if ((m = /^(?:p|阶段|階段|phase|フェーズ)([1-9])$/.exec(t)))
        out = { key: "p" + m[1], order: 70 + Number(m[1]), code: "phase", n: Number(m[1]), raw: text }
    else if (/^(转场|轉場|フェーズ移行|transition)$/.test(t)) out = { key: "trans", order: 80, code: "trans", n: 0, raw: text }
    else if (/^(结束|結束|通关|通關|終了|ending|end)$/.test(t)) out = { key: "end", order: 95, code: "end", n: 0, raw: text }
    else out = { key: "x:" + t, order: 85, code: "raw", n: 0, raw: text }
    phaseCache[text] = out
    return out
}

function fitsCurrent(item, duty) {
    return !!duty && !!duty.content_id && (item.content_id === duty.content_id || item.content_id === 0)
        && (item.region === "ALL" || item.region === duty.region)
}

// Similar entries opened in the dialog stay in the group of their visible head.
function grouped(entries, describe) {
    const map = ({}), list = []
    let last = null
    for (const entry of entries) {
        let group = entry.member ? last : null
        if (!group) {
            const made = describe(entry.row.content)
            group = map[made.key]
            if (!group) {
                group = map[made.key] = Object.assign({ items: [], cap: 0, go: "", stage: true }, made)
                list.push(group)
            }
        }
        group.items.push(entry)
        last = group
    }
    return list.sort((a, b) => a.order - b.order || a.label.localeCompare(b.label))
}

// Qt.escapeHtml (Qt 6.12): &, <, > and " as entities, which StyledText and RichText read back.
function escaped(text) {
    return Qt.escapeHtml(String(text))
}

// `text` as StyledText with every occurrence of `term` (lower case) in `color` and bold.
// Everything the player wrote is escaped first, so it can never act as markup.
function highlight(text, term, color) {
    var source = String(text)
    if (!term) return escaped(source)
    var low = source.toLowerCase(), out = "", at = 0, hit
    // toLowerCase can change a string's length (İ); then the offsets no longer line up.
    if (low.length !== source.length) return escaped(source)
    while ((hit = low.indexOf(term, at)) >= 0) {
        out += escaped(source.slice(at, hit)) + '<font color="' + color + '"><b>'
             + escaped(source.slice(hit, hit + term.length)) + "</b></font>"
        at = hit + term.length
    }
    return out + escaped(source.slice(at))
}

// Where a reminder is shown, each status it names gets the game's icon in front (owner,
// 2026-12-06), as the CN wiki draws them. Display only: the text itself never holds an icon, so
// copying it or making a macro from it stays plain text. `marks` is StatusCatalog::marks(language):
// [{ name, source, ratio }], longest name first so 物理受伤加重 wins over 受伤加重. A Latin name
// matches as a whole word and in its own case (Stun, not "stunning"); the result is StyledText,
// the hit of a search marked as highlight() does, every piece the player wrote escaped. A katakana
// name inside a longer katakana word is not the status (スタン in スタンス). `size` is the icon's
// height in pixels; `lines` turns line breaks into <br> for a Text that wraps; `styled` keeps the
// spacing for a StyledText Text (keptSpacing), which would fold it.
var markPatterns = Object.create(null)
var KATAKANA = /^[\u30a0-\u30ff]$/
var KATAKANA_NAME = /^[\u30a0-\u30ff]+$/
function markPattern(marks) {
    var key = marks.map(function (mark) { return mark.name }).join("\u0001")
    var known = markPatterns[key]
    if (known) return known
    var parts = marks.map(function (mark) {
        var name = mark.name.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")
        return /^[A-Za-z][A-Za-z ]*$/.test(mark.name) ? "\\b" + name + "\\b" : name
    })
    known = markPatterns[key] = new RegExp(parts.join("|"), "g")
    return known
}
function withStatusIcons(text, term, color, marks, size, lines, styled) {
    var source = String(text === undefined || text === null ? "" : text)
    var marked = function (piece) {
        var html = highlight(piece, term, color)
        return lines ? html.replace(/\r?\n/g, "<br>") : html
    }
    var finished = function (html) { return styled ? keptSpacing(html) : html }
    if (!marks || !marks.length) return finished(marked(source))
    var byName = Object.create(null)
    for (var i = 0; i < marks.length; ++i) byName[marks[i].name] = marks[i]
    var pattern = markPattern(marks), out = "", at = 0, hit
    pattern.lastIndex = 0
    while ((hit = pattern.exec(source)) !== null) {
        var end = hit.index + hit[0].length
        if (KATAKANA_NAME.test(hit[0])
                && (KATAKANA.test(source.charAt(hit.index - 1)) || KATAKANA.test(source.charAt(end)))) {
            pattern.lastIndex = hit.index + 1
            continue
        }
        var mark = byName[hit[0]]
        out += marked(source.slice(at, hit.index))
            + '<img src="' + escaped(mark.source) + '" height="' + Math.round(size)
            + '" width="' + Math.round(size * (mark.ratio || 0.75)) + '" align="middle">'
            + marked(hit[0])
        at = end
    }
    return finished(out + marked(source.slice(at)))
}

// StyledText (HTML 3.2) folds each run of white space into one space and drops the spaces that
// start a line, so a reminder laid out with spaces would lose its layout in the float (audit
// 2026-12-06, R2a-3). The entities it keeps stand in for them: the spaces that start a line and
// every space after the first of a run as &nbsp;, a tab as four spaces, an ideographic space as
// &emsp; (its width). Only the text between the tags is touched: what the player wrote is escaped,
// so every "<" in `html` opens a tag of this file.
function keptSpacing(html) {
    return html.replace(/<[^>]*>|[ \t\u3000]+/g, function (run, at) {
        if (run.charAt(0) === "<") return run
        var breakable = at > 0 && !/(<br>|\n)$/.test(html.slice(Math.max(0, at - 4), at))
        var out = ""
        for (var i = 0; i < run.length; ++i) {
            if (run.charAt(i) === "\u3000") {
                out += "&emsp;"
                continue
            }
            for (var n = run.charAt(i) === "\t" ? 4 : 1; n > 0; --n) {
                out += breakable ? " " : "&nbsp;"
                breakable = false
            }
        }
        return out
    })
}

// A macro as an edited one is saved: line breaks as "\n" and the empty lines after its last line
// left out. The Collector counts every line of a macro (CommunityContent.MacroError), so a final
// line break would make a 15-line macro one it refuses to copy or publish (audit 2026-12-06, R2b-1).
function macroText(body) {
    var lines = String(body === undefined || body === null ? "" : body).replace(/\r\n/g, "\n").split("\n")
    while (lines.length > 1 && !lines[lines.length - 1].trim()) lines.pop()
    return lines.join("\n")
}

// A reminder has no title of its own (owner, 2026-12-06: a title only repeated the text). The
// Collector and the shared library still require one, and older versions show it, so the stored
// title is the body's first sentence, derived again at every save: up to the first 。！？；, at
// most 40 characters counted as code points (cut after the last comma before that when there is
// one), so an emoji is never split (spread counts code points; Array.from counts UTF-16 units in
// Qt's engine). A run of spaces or tabs becomes one space and what no single-line field may hold
// (Match.withoutRefused) is left out. A body that leaves nothing is an empty body: the editor
// refuses it, as the Collector does (empty_body). CommunityContent.ReminderTitle derives the same;
// tests/Fixtures/shared-calibration/community-text-vectors.json (reminder_title) holds both to it.
function reminderTitle(body) {
    var lines = String(body === undefined || body === null ? "" : body).split(/\r?\n/)
    var line = ""
    for (var i = 0; i < lines.length && !line; ++i)
        line = Match.withoutRefused(lines[i].replace(/\s+/g, " "), false).trim()
    var end = line.search(/[。！？；!?;]/)
    var chars = [...(end > 0 ? line.slice(0, end) : line)]
    if (chars.length > 40) {
        var cut = chars.slice(0, 40)
        var comma = Math.max(cut.lastIndexOf("，"), cut.lastIndexOf(","), cut.lastIndexOf("、"))
        chars = comma >= 8 ? cut.slice(0, comma) : cut
    }
    return chars.join("").trim()
}

// The line of `body` that holds `term`, cut so that the hit is in view; "" when none does.
function snippet(body, term) {
    if (!term) return ""
    var lines = String(body).split(/\r?\n/)
    for (var i = 0; i < lines.length; ++i) {
        var at = lines[i].toLowerCase().indexOf(term)
        if (at >= 0) return at > 16 ? "…" + lines[i].slice(at - 10) : lines[i]
    }
    return ""
}
