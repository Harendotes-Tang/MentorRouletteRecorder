#!/usr/bin/env python3
"""The public calibration repository's GitHub Action, as a command line.

Run by tools/publish_issue.sh and tools/sweep_issues.sh, which .github/workflows/publish-calibration.yml calls:

  check          decide one submission against the repository; for a new code, write its code file
  update-index   decide the same submission again and write index.json and submissions.json, pinning a
                 new code to the commit that added its file (--commit), recomputing the marks
                 (``conflicting``, ``shape_prior``) of that region and build and of its later builds, and
                 naming the codes this one disagrees with for the reply (plan section 20.4)
  push-failed    turn the last result into a maintainer error once the workflow gave up pushing
  field          print one validated field of the last result, for the shell
  event-field    print the issue number or the submitter's login from an event file, validated
  unchanged      guard a push or reply against a freshly fetched REST Issue snapshot
  pending        list open submissions nobody has answered yet, from `gh api --paginate` output
  wrap-event     wrap a REST issue object as an event file
  revoke         maintainer: mark a code revoked in index.json, recomputing the marks; every
                 account on it is then held for that region and build until `lift`
  restore        maintainer: put a revoked code back in use after checking it, recomputing the marks;
                 for a correct code that a replacement or a mistaken `revoke` took out of use
  remark         maintainer: recompute the marks of every region and build in index.json, or of the ones
                 named with --region and --build, and write the files (a one-off backfill after the marks
                 changed meaning; publication and revocation recompute them on their own)
  lift           maintainer: after review, let one held account submit for that region and build again
  prune          maintainer: take the builds named with --region and --build out, with their entries,
                 ledger rows and code files; prints the plan and changes nothing unless --apply is given
  evidence lift  maintainer: after review, end one candidate's quarantine in evidence-ledger.json and
                 rewrite the quarantine hints of index.json from it
  evidence compact
                 maintainer: drop the evidence-ledger.json rows no Issue can count again (retired codes,
                 template observations, older epochs, superseded receipts); prints the counts and changes
                 nothing unless --apply is given
  report         validate one "report a wrong calibration" issue, for labelling and one reply

``check`` and ``update-index`` read whether the issue is still open and still unanswered from
``--live`` (the full REST Issue from ``gh api repos/<repo>/issues/<number>``) when it is given.
Its author, title and body also decide: the queued event is only an issue-number locator.
A submission left open for a maintainer carries an answer label, and the event of an edit, a
relabel or a delivery queued behind the run that answered it still shows the labels of the moment it
fired, so only the issue as it is now can tell that it was answered. Without ``--live`` the event's
own state and labels decide, and an answer label skips the issue just the same.

``report`` publishes nothing and revokes nothing: a report is a reason for a maintainer to look, and
a count of reports must never be able to take a working calibration down. It only decides whether the
form was filled in, which labels the issue gets, and what the single reply says. Because the issue is
left open, it takes the state and the labels from ``--live`` (the issue as it is now) rather than from
the event, so a redelivered event cannot answer the same report twice.

Untrusted input - the issue title, the body, the submitter's login - is read only from JSON files
named on the command line, never from arguments or the environment. Every decision writes result.json
and comment.md into --out and prints the result as one line of ASCII JSON, so no issue text can start
a line of the Actions log (and be read as a workflow command). When a newly published code disagrees
with codes already published (``conflicts``), --out also gets one ``conflict-<issue>.md`` per issue that
submitted one of those codes: built from constants, validated issue numbers and fixed field names only.

Exit codes: 0 a result was written, whatever it decided; 2 bad invocation or unreadable helper input;
3 an invariant broke (update-index disagreeing with check, the new code's file missing).
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import re
import sys
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Any, Iterator

import evidence
import index as repo_index
import issue as issue_form
from community_classification import classify as classify_community
import rebuild
import sharecode

OWNER = "Harendotes-Tang"
REPOSITORY = "MentorRecorder-Calibrations"
ISSUE_FORM = "share-calibration.yml"
REPORT_FORM = "report-calibration.yml"
CODE_FIELD_ID = "code"
BASIS_FIELD_ID = "basis"

SUBMISSION_LABEL = "share-calibration"
REPORT_LABEL = "calibration-report"
LABEL_PUBLISHED = "published"
LABEL_REJECTED = "rejected"
LABEL_MAINTAINER = "needs-maintainer"
# Added to a submission and to every issue of the codes it disagrees with (plan section 20.4). Not an
# answer label: a submission is answered by the label above, and a rival issue was answered long ago.
LABEL_CONFLICTING = "conflicting"
ANSWER_LABELS = frozenset({LABEL_PUBLISHED, LABEL_REJECTED, LABEL_MAINTAINER, "evidence-waiting"})
REPORT_LABELS = "%s evidence-waiting" % REPORT_LABEL
TEMPLATES_DIRECTORY = "templates"
MAX_PENDING = 50
MAX_INPUT_BYTES = 16 * 1024 * 1024
# Issues named per rival code in a reply, and commented on: the earliest ones, so a popular code that
# disagrees does not turn one submission into dozens of comments. A publication also names at most
# MAX_RIVAL_ISSUES_TOTAL issues over all its rivals together, the most submitted rivals first.
MAX_RIVAL_ISSUES = 8
MAX_RIVAL_ISSUES_TOTAL = 8
# How a reply names the fields two codes disagree on (index.DISPUTE_FIELDS), in that order.
DISPUTE_FIELD_NAMES = {"zone": "换区报文", "territory": "区域报文", "job": "职业报文", "match": "匹配报文"}

SKIPPED = "skipped"
PUBLISHED = repo_index.PUBLISHED
ADDED = repo_index.ADDED
DUPLICATE = repo_index.DUPLICATE
REFUSED = repo_index.REFUSED
RECEIVED = "received"
ERROR = "error"
STATUSES = (SKIPPED, PUBLISHED, ADDED, DUPLICATE, REFUSED, RECEIVED, ERROR)
CLOSE_COMPLETED = "completed"
CLOSE_NOT_PLANNED = "not planned"

NOT_OPEN = "NOT_OPEN"
NOT_LABELLED = "NOT_LABELLED"
COMMUNITY_FORMAT = "COMMUNITY_FORMAT"
NOT_AN_ISSUE = "NOT_AN_ISSUE"
EVENT_UNREADABLE = "EVENT_UNREADABLE"
ACCOUNT_LOOKUP_FAILED = "ACCOUNT_LOOKUP_FAILED"
ACCOUNT_MISMATCH = "ACCOUNT_MISMATCH"
ACCOUNT_NOT_PERSONAL = "ACCOUNT_NOT_PERSONAL"
NOT_CONFIRMED = "NOT_CONFIRMED"
ALREADY_ANSWERED = "ALREADY_ANSWERED"
TEMPLATE_UNKNOWN = "TEMPLATE_UNKNOWN"
STRUCTURE_INVALID = "STRUCTURE_INVALID"
TEMPLATES_BROKEN = "TEMPLATES_BROKEN"
INDEX_CORRUPT = "INDEX_CORRUPT"
PUSH_FAILED = "PUSH_FAILED"
UNEXPECTED_STATUS = "UNEXPECTED_STATUS"
CODE_FILE_MISSING = "CODE_FILE_MISSING"

_LOGIN = re.compile(r"[A-Za-z0-9-]{1,39}")
_CODE_PATH = re.compile(r"(?:cn|global|tc)/[A-Za-z0-9][A-Za-z0-9._-]{0,127}/[0-9a-f]{12}\.mrc")
_COMMIT_MESSAGE = re.compile(r"[A-Za-z0-9 ._:#()/-]{1,200}")
_ISSUE_NUMBER = re.compile(r"[1-9][0-9]{0,9}")
_ECHOED_DETAILS = frozenset({sharecode.E_UNKNOWN_KEY, sharecode.E_DUPLICATE_KEY})

MATCH_SOURCE_NAMES = {
    "REPLY_STATE": "排本回执里的「已匹配」状态",
    "ANNOUNCEMENT": "独立的「匹配成功」报文",
    "MARKER_OFFSET": "独立的「匹配成功」报文（轮盘编号位置由分享者观察得出）",
    "QUEUE_REQUEST": "按排本申请推断（其他玩家的软件使用前会先征求同意）",
}

_FORM_PROBLEMS = {
    issue_form.BODY_MISSING: "Issue 正文是空的，没有读到校准码。",
    issue_form.BODY_TOO_LARGE: "Issue 正文太长，不是软件预填的表单。",
    issue_form.CODE_MISSING: "没有在「校准码」一栏读到校准码。",
    issue_form.CODE_AMBIGUOUS: "正文里有不止一个「校准码」栏目，无法确定要提交的是哪一个。",
    issue_form.BASIS_AMBIGUOUS: "正文里有不止一个「这份校准码的来源」栏目，无法确定填的是哪一项。",
    issue_form.BASIS_INVALID: "「这份校准码的来源」一栏被改动过，请在软件里重新打开分享页面，不要改动该栏。",
    issue_form.CONFIRM_MISSING: "正文里没有「确认」栏目。",
    issue_form.CONFIRM_AMBIGUOUS: "正文里有不止一个「确认」栏目。",
}
_FORM_ADVICE = "请在软件里点「分享给其他玩家」重新打开预填好的页面提交，不要改动表单的栏目。"
# Problems whose text already says what to do, so the advice above is not repeated after them.
_FORM_PROBLEMS_WITH_ADVICE = frozenset({issue_form.BASIS_INVALID})

_REFUSALS = {
    COMMUNITY_FORMAT: "这是「提醒与宏」投稿的格式，不是共享校准码，因此不在这里受理。",
    repo_index.ACCOUNT_TOO_NEW: "提交校准码的 GitHub 账号需要注册满 30 天，这个账号还不满 30 天。满 30 天后可以重新提交，"
                                "也可以把校准码交给注册满 30 天的玩家代为提交。",
    repo_index.REVOKED: "完全相同的校准码之前发布过，但已被撤回（由维护者撤销，或其提交者已用另一份替换），不再自动发布。"
                        "如果你确认这一份是正确的，请在本 Issue 下留言说明，维护者核实后可以恢复它。",
    repo_index.PAYLOAD_MISMATCH: "校准码里的客户端版本号无法作为仓库目录名（需要以字母或数字开头），因此无法发布。",
    repo_index.BUILD_NOT_INDEXABLE: "校准码里的客户端版本号不是游戏客户端的版本号格式（形如 2026.09.01.0000.0000），因此无法发布。",
    repo_index.BUILD_IN_FUTURE: "校准码里的客户端版本号所含的日期晚于提交日（按 UTC 计算）的次日，不是已经发布的游戏客户端版本，"
                                "因此无法发布。",
    repo_index.ACCOUNT_HELD: "这个 GitHub 账号此前为 {where} 提交的校准码已被维护者撤回。为避免有误的校准码反复出现，"
                             "这个账号为该区服与客户端版本提交的校准码须先经维护者复核，复核之前不再受理。",
    repo_index.ACCOUNT_BUILD_LIMIT: "这个 GitHub 账号已为 {where} 先后提交过 %d 份不同的校准码，达到上限，不再受理新的一份。"
                                    % repo_index.MAX_CODES_PER_ACCOUNT_BUILD,
    repo_index.ACCOUNT_DAILY_LIMIT: "每个 GitHub 账号每天最多为 %d 个区服与客户端版本提交校准码，这个账号今天的次数已经用完。"
                                    "日期按 UTC 计算，即北京时间每天 8:00 起算新的一天。" % repo_index.MAX_BUILDS_PER_ACCOUNT_DAY,
    ACCOUNT_MISMATCH: "无法确认提交这个 Issue 的 GitHub 账号（账号可能刚改过名或已被删除），因此没有受理。",
    ACCOUNT_NOT_PERSONAL: "只受理个人 GitHub 账号的提交，机器人与组织账号不受理。",
    NOT_CONFIRMED: "没有勾选「上面的来源属实，我已在软件里核对过」。请先在软件里核对，确认无误后再提交。",
    TEMPLATE_UNKNOWN: "这份校准码依据的随包模板本仓库还不认识：生成它的软件版本比仓库支持的新，或者已经过旧。"
                      "请先把软件更新到最新版本再分享；如果已经是最新版本，请等待维护者更新本仓库。",
    STRUCTURE_INVALID: "校准码与它依据的随包模板对不上（例如字段超出了报文长度，或两条报文用了同一个编号），"
                       "不是软件正常生成的校准码。",
}
_REFUSAL_TAIL = "本 Issue 自动关闭。修正后请重新提交一个新的 Issue；编辑已经关闭的 Issue 不会被重新处理。"
# Refusals that no edit of the code can fix get their own last line.
_REFUSAL_TAILS = {
    COMMUNITY_FORMAT: "本 Issue 自动关闭。分享提醒与宏请在软件里投稿，或使用「Share a mentor reminder or macro」表单新开一个 Issue。",
    repo_index.ACCOUNT_HELD: "本 Issue 自动关闭。如认为撤回有误，请在本 Issue 下留言说明情况；"
                             "维护者复核并解除限制后，可以重新提交一个新的 Issue。",
    repo_index.ACCOUNT_BUILD_LIMIT: "本 Issue 自动关闭。如确有必要再提交一份，请在本 Issue 下留言说明情况，维护者会查看。",
    repo_index.ACCOUNT_DAILY_LIMIT: "本 Issue 自动关闭。次数恢复后请重新提交一个新的 Issue；编辑已经关闭的 Issue 不会被重新处理。",
}


@dataclass(frozen=True)
class Result:
    """One decision about one issue. Every field is either a constant of this module or validated data."""

    status: str
    reason: str | None = None
    detail: str | None = None
    issue: int | None = None
    region: str | None = None
    game_build: str | None = None
    code_sha256: str | None = None
    match_source: str | None = None
    file: str | None = None
    submitters: int | None = None
    title_mismatch: bool = False
    echo: str | None = None
    replaced: tuple = ()
    replaced_revoked: tuple = ()
    # issue.BASIS_CALIBRATED or issue.BASIS_VERIFIED, as the form said; None before the form was read.
    basis: str | None = None
    # The published codes this one disagrees with (plan section 20.4), most submitters first, then oldest, each
    # {"code": <12 hex>, "issues": [ascending issue numbers, at most MAX_RIVAL_ISSUES], "fields": [names]};
    # at most MAX_RIVAL_ISSUES_TOTAL issues over all items.
    conflicts: tuple = ()

    @property
    def label(self) -> str:
        if self.status in (PUBLISHED, ADDED, DUPLICATE):
            return LABEL_PUBLISHED
        return {REFUSED: LABEL_REJECTED, ERROR: LABEL_MAINTAINER}.get(self.status, "")

    @property
    def close_reason(self) -> str:
        if self.status in (PUBLISHED, ADDED, DUPLICATE):
            return CLOSE_COMPLETED
        return CLOSE_NOT_PLANNED if self.status == REFUSED else ""

    def commit_messages(self) -> tuple:
        if self.code_sha256 is None or self.status not in (PUBLISHED, ADDED):
            return "", ""
        what = "%s %s %s" % (self.region, self.game_build, self.code_sha256[:12])
        code_message = "calibration: add " + what if self.status == PUBLISHED else ""
        return code_message, "index: %s %s (issue #%s)" % (self.status, what, self.issue)

    def conflict_issues(self) -> tuple:
        """The issues the shell comments on and labels: every issue of every rival code, each once, ascending.

        Only when a new, differing code was published. One more account joining an existing code changes
        nothing the rival issues were not already told, so those closed issues are not commented on again:
        the reply to the submitter still names them, and the submitter's own issue is still labelled.
        """
        if self.status != PUBLISHED:
            return ()
        return tuple(sorted({number for item in self.conflicts for number in item["issues"]}))

    def to_json(self) -> dict:
        code_message, index_message = self.commit_messages()
        return {
            "status": self.status,
            "reason": self.reason,
            "detail": self.detail,
            "issue": self.issue,
            "region": self.region,
            "game_build": self.game_build,
            "code_sha256": self.code_sha256,
            "code_sha12": self.code_sha256[:12] if self.code_sha256 else None,
            "match_source": self.match_source,
            "file": self.file,
            "submitters": self.submitters,
            "replaced": [code[:12] for code in self.replaced],
            "label": self.label,
            "close_reason": self.close_reason,
            "code_commit_message": code_message,
            "index_commit_message": index_message,
            "basis": self.basis,
            "conflicts": [{"code": item["code"], "issues": list(item["issues"]), "fields": list(item["fields"])}
                          for item in self.conflicts],
            "conflict_issues": " ".join(str(number) for number in self.conflict_issues()),
            "conflict_label": LABEL_CONFLICTING if self.conflicts else "",
            "comment": compose_comment(self),
        }


# --------------------------------------------------------------------------- the reply


def _where(result: Result) -> str:
    return "`%s` `%s`" % (result.region, result.game_build)


def _summary(result: Result) -> list:
    return [
        "- 区服与客户端版本：" + _where(result),
        "- 校准码编号：`%s`" % result.code_sha256[:12],
        "- 匹配方式：" + MATCH_SOURCE_NAMES.get(result.match_source, "未知"),
    ]


_REPLACED_REVOKED = "已用这份校准码替换你此前为该版本提交的那一份（旧码已撤回）。"
_REPLACED_KEPT = "已用这份校准码替换你此前为该版本提交的那一份（那一份仍有其他账号提交，因此继续保留）。"


def _replacement(result: Result) -> str:
    """How this submission replaced the account's earlier code, or an empty string when it did not."""
    if not result.replaced:
        return ""
    return _REPLACED_REVOKED if result.replaced_revoked else _REPLACED_KEPT


_VERIFIED_ADDED = ("**已计入。** 你的软件在本机核实通过了这份校准码，现在共有 %d 个账号提交或核实过它，"
                   "账号越多，其他玩家的软件越优先核实它。")
_VERIFIED_PUBLISHED = "这份校准码此前没有发布过，现在以你的核实通过为准发布。"
# What a player's client does with two codes of one build that disagree (plan section 20.5): it prefers, among
# codes with as many submitters, the one whose match message has the shape of the profile that machine itself
# verified on the previous build. The repository's shape_prior only orders download and verification.
_CONFLICT_RULE = ("提交人数相同时，玩家的软件优先使用匹配报文结构与它自己在上一版本核实过的档案一致的那一份；"
                  "仓库记录的结构先验（`shape_prior`）只决定下载与核实的先后。没有这样的依据时，两份都要先在玩家本机完整核实才会启用，"
                  "直到其中一份被更多玩家提交或核实通过。")
_CONFLICT_ADVICE = _CONFLICT_RULE + "如果你确定自己这份是对的，不需要做什么；如果后来发现是自己这份有误，在软件里重新分享一次即可替换。"
_CONFLICT_NOTICE = ("**提示：后来提交的校准码（Issue #%d）与你这份在「%s」上不一致。** " + _CONFLICT_RULE
                    + "如果后来发现是自己这份有误，在软件里重新分享一次即可替换。")
_SIGNATURE = "<sub>MentorRecorder 共享校准 · 自动回复</sub>"


def _issue_reference(result: Result, number: int) -> str:
    """``#N`` in a publication; in any other reply ``＃N``, which GitHub does not link.

    A link puts a cross-reference on the rival issue's timeline. A publication tells the rival issues anyway,
    but one more account joining a code would add another reference to every rival issue each time.
    """
    text = "#%d" % number
    return text if result.status == PUBLISHED else issue_form.escape_inline(text)


def _conflict_paragraph(result: Result) -> list:
    """The reply's note on the codes this one disagrees with: one sentence per rival, then the advice once."""
    if not result.conflicts:
        return []
    sentences = []
    for item in result.conflicts:
        if item["issues"]:
            where = "（Issue %s）" % "、".join(_issue_reference(result, number) for number in item["issues"])
        else:
            where = "（校准码编号 `%s`）" % item["code"]
        sentences.append("**提示：仓库里已有另一份同版本的校准码与这份在「%s」上不一致**%s。" % ("、".join(item["fields"]), where))
    return ["".join(sentences) + _CONFLICT_ADVICE, ""]


def compose_conflict_notice(result: Result, rival_issue: int) -> str:
    """The comment left on ``rival_issue``, an issue of a code the new submission disagrees with (plan section 20.4).

    Only constants, the two issue numbers and fixed field names: nothing anybody wrote reaches it.
    """
    named = {name for item in result.conflicts if rival_issue in item["issues"] for name in item["fields"]}
    fields = "、".join(name for name in DISPUTE_FIELD_NAMES.values() if name in named)
    return "\n".join([_CONFLICT_NOTICE % (result.issue, fields), "", _SIGNATURE]) + "\n"


def _refusal_text(result: Result) -> str:
    if result.reason in _FORM_PROBLEMS:
        advice = "" if result.reason in _FORM_PROBLEMS_WITH_ADVICE else _FORM_ADVICE
        return _FORM_PROBLEMS[result.reason] + advice
    if result.reason == repo_index.CODE_INVALID:
        token = result.detail or ""
        tail = "：" + result.echo if result.echo else ""
        return "校准码无法使用：%s（`%s`%s）" % (sharecode.MESSAGES.get(token, "校准码无法使用。"), token, tail)
    text = _REFUSALS.get(result.reason, "校准码没有通过校验（`%s`）。" % result.reason)
    return text.format(where=_where(result))


def compose_comment(result: Result) -> str:
    """The reply posted on the issue (Chinese). Empty for a skipped issue."""
    if result.status == SKIPPED:
        return ""
    verified = result.basis == issue_form.BASIS_VERIFIED
    if result.status == PUBLISHED:
        opening = ("**已发布，并%s**" % _replacement(result)) if result.replaced else "**已发布。** 谢谢分享！"
        lines = [opening, ""] + ([_VERIFIED_PUBLISHED, ""] if verified else [])
        lines += [*_summary(result), "", *_conflict_paragraph(result),
                  "其他玩家的软件在游戏更新后会自动下载它，先在自己的本机流量里按结构核实：至少要等登录时的换区报文核实通过，"
                  "才会用它记录；开始记录后，排本与进本报文仍会继续核实。之后若被判出与本机流量矛盾，软件会停用它，"
                  "并把它生成的记录标记为待复核。",
                  "下载源有缓存：raw.githubusercontent.com 几分钟内可见，jsDelivr 最多约 12 小时。", "", "本 Issue 自动关闭。"]
    elif result.status == ADDED:
        opening = _VERIFIED_ADDED if verified else (
            "**已计入。** 完全相同的校准码之前已经有人发布过，你的提交已计入：现在共有 %d 个 GitHub 账号提交了它，"
            "提交的账号越多，其他玩家的软件越优先核实它。")
        lines = [opening % result.submitters, "", *_summary(result), "", *_conflict_paragraph(result)]
        if result.replaced:
            lines += [_replacement(result), ""]
        lines += ["本 Issue 自动关闭。"]
    elif result.status == DUPLICATE:
        lines = ["**没有重复计数。** 这个 GitHub 账号之前已经提交过这份校准码。", "", *_summary(result), "", "本 Issue 自动关闭。"]
    elif result.status == REFUSED:
        lines = ["**没有受理。** " + _refusal_text(result), "", _REFUSAL_TAILS.get(result.reason, _REFUSAL_TAIL)]
    else:
        lines = ["**自动发布遇到了仓库这边的问题**（`%s`），这不是你的校准码的问题。" % result.reason, "",
                 "本 Issue 保持打开，维护者会处理；请不要重复提交。"]
    if result.title_mismatch:
        lines += ["", "提示：标题里写的区服或客户端版本与校准码不一致，已按校准码本身处理。"]
    lines += ["", _SIGNATURE]
    return "\n".join(lines) + "\n"


# --------------------------------------------------------------------------- a report of a wrong calibration

_REPORT_RECEIVED = "**已自动归类为待补结构化证据，普通文字不计票。**"
_REPORT_OPEN = "本 Issue 保持打开。请在软件中预览并复制最小摘要，使用「共享校准证据」表单提交；系统按固定规则自动处理，不会因文字举报撤回码或冻结账号。"
_REPORT_ADVICE = "请用「报告校准有误」表单重新提交，不要改动栏目标题；也可以直接在本 Issue 下补齐。本 Issue 保持打开。"
_REPORT_PROBLEMS = {
    issue_form.BODY_MISSING: "Issue 正文是空的。",
    issue_form.BODY_TOO_LARGE: "Issue 正文太长，不是表单填出来的。",
    issue_form.REPORT_REGION_MISSING: "没有在「区服」栏目读到内容。",
    issue_form.REPORT_REGION_AMBIGUOUS: "正文里有不止一个「区服」栏目。",
    issue_form.REPORT_REGION_INVALID: "「区服」栏目的内容不是表单里的选项（CN、TC 或 GLOBAL）。",
    issue_form.REPORT_BUILD_MISSING: "没有在「游戏版本」栏目读到内容。",
    issue_form.REPORT_BUILD_AMBIGUOUS: "正文里有不止一个「游戏版本」栏目。",
    issue_form.REPORT_BUILD_INVALID: "「游戏版本」栏目里的不是一个客户端版本号（形如 2026.09.01.0000.0000）。",
    issue_form.REPORT_SYMPTOM_MISSING: "没有在「现象」栏目读到内容。",
    issue_form.REPORT_SYMPTOM_AMBIGUOUS: "正文里有不止一个「现象」栏目。",
    issue_form.REPORT_SYMPTOM_INVALID: "「现象」栏目的内容不是表单里的选项。",
}


@dataclass(frozen=True)
class ReportResult:
    """One decision about one report. Every field is a constant of this module or a validated option.

    Nothing the reporter wrote is carried here: the region, the build and the symptom are values the
    form offers, and the free-form 说明 is recorded only as present or absent. The reply is therefore
    built from constants alone and can echo nothing.
    """

    status: str
    reason: str | None = None
    issue: int | None = None
    region: str | None = None
    game_build: str | None = None
    symptom: str | None = None
    note: bool = False

    @property
    def labels(self) -> str:
        """The labels the shell adds, space separated. A skipped issue is not touched at all."""
        return "" if self.status == SKIPPED else REPORT_LABELS

    def to_json(self) -> dict:
        return {
            "status": self.status, "reason": self.reason, "issue": self.issue, "region": self.region,
            "game_build": self.game_build, "symptom": self.symptom, "note": self.note,
            "labels": self.labels, "comment": compose_report_comment(self),
        }


def compose_report_comment(result: ReportResult) -> str:
    """The one reply posted on a report (Chinese). Empty for a skipped issue."""
    if result.status == SKIPPED:
        return ""
    if result.status == RECEIVED:
        lines = [_REPORT_RECEIVED, "", _REPORT_OPEN]
    elif result.status == REFUSED:
        problem = _REPORT_PROBLEMS.get(result.reason, "没有读到表单里的栏目。")
        lines = ["**没有读全报告的内容。** " + problem, "", _REPORT_ADVICE]
    else:
        lines = ["**处理这个报告时遇到了仓库这边的问题**（`%s`）。" % result.reason, "",
                 "本 Issue 保持打开，维护者会查看。"]
    return "\n".join(lines + ["", "<sub>MentorRecorder 共享校准 · 自动回复</sub>"]) + "\n"


def evaluate_report(event: Any, live: Any) -> ReportResult:
    """One report issue decided. Publishes, revokes and closes nothing.

    ``live`` is ``gh issue view --json state,labels`` taken just now. A report is left open, so the
    only thing standing between a redelivered or replayed event and a second reply is the answer
    label the first run added -- and the event remembers the labels as they were when it fired. The
    state and the labels therefore come from ``live``; only the body comes from the event. Anything
    unreadable in ``live`` skips without a reply: an unanswered report is a maintainer noticing a
    label, while a duplicate reply is noise nobody can take back.
    """
    issue = event.get("issue") if isinstance(event, dict) else None
    if not isinstance(issue, dict) or not _positive_int(issue.get("number")):
        return ReportResult(ERROR, EVENT_UNREADABLE)
    number = issue["number"]
    if "pull_request" in issue:
        return ReportResult(SKIPPED, NOT_AN_ISSUE, issue=number)
    state = live.get("state") if isinstance(live, dict) else None
    if not isinstance(state, str) or state.upper() != "OPEN" or not isinstance(live.get("labels"), list):
        return ReportResult(SKIPPED, NOT_OPEN, issue=number)
    labels = _label_names(live)
    if classify_community(live if "body" in live else issue, labels) != "other" or REPORT_LABEL not in labels:
        return ReportResult(SKIPPED, NOT_LABELLED, issue=number)
    if labels & ANSWER_LABELS:
        return ReportResult(SKIPPED, ALREADY_ANSWERED, issue=number)
    form = issue_form.parse_report(issue.get("body"))
    if not form.readable:
        return ReportResult(REFUSED, form.problem, issue=number)
    return ReportResult(RECEIVED, issue=number, region=form.region, game_build=form.game_build,
                        symptom=form.symptom, note=form.has_note)


# --------------------------------------------------------------------------- deciding


@dataclass(frozen=True)
class _Issue:
    number: int
    user_id: int
    login: str
    user_type: Any
    title: Any
    body: Any


def _positive_int(value: Any) -> bool:
    return type(value) is int and value > 0


def _label_names(issue: dict) -> set:
    labels = issue.get("labels")
    if not isinstance(labels, list):
        return set()
    return {label.get("name") for label in labels if isinstance(label, dict) and isinstance(label.get("name"), str)}


# ``evaluate`` without a live view of the issue: the event's own state and labels decide.
FROM_EVENT = object()


def _issue_now(issue: dict, live: Any) -> tuple:
    """``(open, labels)`` as the issue is now: from ``live`` when the shell read it, else from the event.

    A ``live`` that cannot be read is "not open", as in ``evaluate_report``: a missed answer is picked up
    by a maintainer or the sweep, while a second answer cannot be taken back.
    """
    if live is FROM_EVENT:
        return issue.get("state") == "open", _label_names(issue)
    state = live.get("state") if isinstance(live, dict) else None
    if not isinstance(state, str) or not isinstance(live.get("labels"), list):
        return False, set()
    return state.upper() == "OPEN", _label_names(live)


def _read_issue(event: Any, live: Any = FROM_EVENT) -> tuple:
    # A share-calibration Issue in the community format (marker on the first line, or the community label)
    # is a valid submission in neither lane. It is answered once with a fixed refusal (COMMUNITY_FORMAT) and
    # closed, so its later edits can no longer start jobs in the publish-calibration group. The guard below
    # is also patched into a deployed publish.py by sync_public_repo.refresh_calibration_guard: keep its
    # lines as they are.
    issue = event.get("issue") if isinstance(event, dict) else None
    if not isinstance(issue, dict) or not _positive_int(issue.get("number")):
        return None, Result(ERROR, EVENT_UNREADABLE)
    number = issue["number"]
    if "pull_request" in issue:
        return None, Result(SKIPPED, NOT_AN_ISSUE, issue=number)
    is_open, labels = _issue_now(issue, live)
    if not is_open:
        return None, Result(SKIPPED, NOT_OPEN, issue=number)
    if SUBMISSION_LABEL not in labels:
        return None, Result(SKIPPED, NOT_LABELLED, issue=number)
    if labels & ANSWER_LABELS:
        return None, Result(SKIPPED, ALREADY_ANSWERED, issue=number)
    if live is not FROM_EVENT:
        # Never fill a partial or mismatched live response with stale event contents.
        if (not _positive_int(live.get("number")) or live["number"] != number or "pull_request" in live
                or not isinstance(live.get("title"), str) or "body" not in live
                or (live["body"] is not None and not isinstance(live["body"], str))
                or not isinstance(live.get("updated_at"), str)):
            return None, Result(SKIPPED, EVENT_UNREADABLE, issue=number)
        issue = live
    if classify_community(issue, labels) != "other":
        return None, Result(REFUSED, COMMUNITY_FORMAT, issue=number)
    user = issue.get("user")
    if not isinstance(user, dict) or not _positive_int(user.get("id")) or not isinstance(user.get("login"), str):
        status = ERROR if live is FROM_EVENT else SKIPPED
        return None, Result(status, EVENT_UNREADABLE, issue=number)
    return _Issue(number, user["id"], user["login"], user.get("type"), issue.get("title"), issue.get("body")), None


def _check_account(submitted: _Issue, account: Any) -> tuple:
    number = submitted.number
    if submitted.user_type not in (None, "User") or not _LOGIN.fullmatch(submitted.login):
        return None, Result(REFUSED, ACCOUNT_NOT_PERSONAL, issue=number)
    if not isinstance(account, dict) or not _positive_int(account.get("id")):
        return None, Result(ERROR, ACCOUNT_LOOKUP_FAILED, issue=number)
    # A deleted author shows as "ghost", an old account every deleted submitter would share: its
    # submission is not accepted, as its author can no longer be confirmed (audit 2026-12-06, N1-3).
    if account["id"] != submitted.user_id or repo_index.is_deleted_account(submitted.user_id, submitted.login) \
            or repo_index.is_deleted_account(account["id"], account.get("login")):
        return None, Result(REFUSED, ACCOUNT_MISMATCH, issue=number)
    if account.get("type") != "User":
        return None, Result(REFUSED, ACCOUNT_NOT_PERSONAL, issue=number)
    created = repo_index.parse_stamp(account.get("created_at"))
    if created is None:
        return None, Result(ERROR, ACCOUNT_LOOKUP_FAILED, issue=number)
    return created, None


def _describe(result: Result, payload: Any, code_sha256: str | None) -> Result:
    if not isinstance(payload, dict):
        return result
    return replace(result, region=payload["region"], game_build=payload["game_build"],
                   code_sha256=code_sha256, match_source=payload["match_source"])


def _check_code(repo: Path, submitted: _Issue) -> tuple:
    """``(payload, code text, basis, None)`` for a code that may be applied, else ``(None, None, None, refusal)``."""
    number = submitted.number
    form = issue_form.parse_body(submitted.body)
    if not form.readable:
        return None, None, None, Result(REFUSED, form.problem, issue=number)
    if not form.confirmed:
        return None, None, None, Result(REFUSED, NOT_CONFIRMED, issue=number)
    decoded = sharecode.decode(form.code)
    if not decoded.valid:
        rejection = decoded.rejection
        echo = issue_form.escape_inline(rejection.detail, 60) if rejection.code in _ECHOED_DETAILS else None
        return None, None, None, Result(REFUSED, repo_index.CODE_INVALID, rejection.code, issue=number, echo=echo)
    payload = decoded.payload
    described = _describe(Result(REFUSED, issue=number), payload, decoded.code_sha256)
    try:
        templates = rebuild.load_templates(repo / TEMPLATES_DIRECTORY)
    except (rebuild.TemplateError, OSError):
        templates = ()
    if not templates:
        return None, None, None, replace(described, status=ERROR, reason=TEMPLATES_BROKEN)
    template = rebuild.find_template(templates, payload)
    if template is None:
        return None, None, None, replace(described, reason=TEMPLATE_UNKNOWN)
    if not rebuild.rebuild(payload, template).built:
        return None, None, None, replace(described, reason=STRUCTURE_INVALID)
    return payload, sharecode.dotnet_trim(form.code), form.basis, None


def _with_title(result: Result, submitted: _Issue) -> Result:
    title = issue_form.parse_title(submitted.title)
    mismatch = result.region is not None and title is not None and title != (result.region, result.game_build)
    return replace(result, title_mismatch=mismatch)


def _from_outcome(number: int, outcome: repo_index.SubmissionOutcome) -> Result:
    base = _describe(Result(outcome.status, outcome.reason, outcome.detail, issue=number), outcome.payload, outcome.code_sha256)
    base = replace(base, replaced=outcome.replaced, replaced_revoked=outcome.replaced_revoked)
    if outcome.status == REFUSED and outcome.reason in repo_index.MAINTAINER_REFUSALS:
        return replace(base, status=ERROR)
    if outcome.status == PUBLISHED:
        return replace(base, file=outcome.new_code_path, submitters=1)
    if outcome.entry is not None:
        return replace(base, file=outcome.entry["path"], submitters=outcome.entry["submitters"])
    return base


def evaluate(repo: Path, event: Any, account: Any, now: dt.datetime, commit: str | None, live: Any = FROM_EVENT) -> tuple:
    """``(Result, SubmissionOutcome or None, code text or None)`` for one issue event.

    ``live`` is a full REST Issue taken just now, or ``FROM_EVENT`` for offline callers.
    """
    submitted, stop = _read_issue(event, live)
    if stop is not None:
        return stop, None, None
    created, stop = _check_account(submitted, account)
    if stop is not None:
        return stop, None, None
    payload, code, basis, stop = _check_code(Path(repo), submitted)
    if stop is not None:
        return _with_title(stop, submitted), None, None
    try:
        state = repo_index.load(Path(repo))
    except repo_index.IndexCorrupt:
        return Result(ERROR, INDEX_CORRUPT, issue=submitted.number), None, None
    outcome = repo_index.add_submission(
        state, payload["region"], payload["game_build"], code, submitted.login, created, now, commit,
        account_id=submitted.user_id, issue=submitted.number, basis=basis)
    result = replace(_from_outcome(submitted.number, outcome), basis=basis)
    return _with_title(result, submitted), outcome, code


# --------------------------------------------------------------------------- commands


class UsageError(Exception):
    pass


def _load_json(path: str) -> tuple:
    try:
        data = Path(path).read_bytes()
        if len(data) > MAX_INPUT_BYTES:
            return False, None
        return True, json.loads(data.decode("utf-8"))
    except (OSError, UnicodeDecodeError, ValueError, RecursionError):
        return False, None


def _now(text: str | None) -> dt.datetime:
    if text is None:
        return dt.datetime.now(dt.timezone.utc)
    moment = repo_index.parse_stamp(text)
    if moment is None:
        raise UsageError("--now must look like 2026-09-16T08:00:00Z")
    return moment


def _note(text: str) -> None:
    """A maintainer-facing note on stderr. Never stdout: that carries one line of ASCII JSON and nothing else."""
    print("publish.py: " + text, file=sys.stderr)


def _fits(state: repo_index.Index) -> str | None:
    """None when the client would read this index whole, else the cap it would pass."""
    try:
        repo_index.check_caps(state)
    except repo_index.IndexFull as full:
        return str(full)
    return None


ALL_MARKS = "all"
CONFLICTING_ONLY = "conflicting"
PREVIOUS_MARKS = "previous"


def _fit_marks(before: repo_index.Index, marked: repo_index.Index, region: str, builds: Any) -> tuple:
    """``(index, kept)``: the most of the recomputed marks of ``builds`` that the client's caps leave room for.

    All of them when they fit (``ALL_MARKS``); else the recomputed ``conflicting`` with no ``shape_prior`` on those
    builds (``CONFLICTING_ONLY``); else ``before``, every mark as it was (``PREVIOUS_MARKS``). A refused index
    would take every published code of every build down with it, and released clients still gate on
    ``conflicting``, so a ``conflicting`` that fits is never dropped to make room: ``shape_prior`` goes first.
    """
    if _fits(marked) is None:
        return marked, ALL_MARKS
    recomputed = {(region, build) for build in builds}
    conflicting_only = replace(marked, entries=tuple(
        {name: value for name, value in entry.items() if name != repo_index.SHAPE_PRIOR}
        if (entry["region"], entry["game_build"]) in recomputed else entry
        for entry in marked.entries
    ))
    if _fits(conflicting_only) is None:
        return conflicting_only, CONFLICTING_ONLY
    return before, PREVIOUS_MARKS


def _with_marks(repo: Path, state: repo_index.Index, region: str, build: str) -> repo_index.Index:
    """``state`` with the section-20.3 marks recomputed from the code files in the checkout.

    ``conflicting`` and ``shape_prior`` of this (region, build) and of the region's later builds, whose
    ``shape_prior`` may read this one (``index.refresh_marks``). The marks cost bytes the submission was not
    measured against, so when they do not fit, ``_fit_marks`` gives up ``shape_prior`` first and then keeps
    the marks the index already had, and says so on stderr.
    """
    marked = repo_index.refresh_marks(state, repo, region, build, log=_note)
    written, kept = _fit_marks(state, marked, region, repo_index.marked_builds(state, region, build))
    if kept == CONFLICTING_ONLY:
        _note("the shape_prior marks would not fit the index; writing the conflicting marks without them")
    elif kept == PREVIOUS_MARKS:
        _note("the recomputed marks would not fit the index; writing it with the marks it had")
    return written


def _rival_conflicts(repo: Path, state: repo_index.Index, result: Result) -> tuple:
    """``Result.conflicts`` for the code ``result`` names, from the index just written (plan section 20.4).

    One item per published code it disagrees with, the most submitted first, then the oldest, then by hash:
    the code's first 12 digits, the issues of the ledger rows on that code (positive, not this issue,
    ascending, the first MAX_RIVAL_ISSUES, and no more than MAX_RIVAL_ISSUES_TOTAL over all items), and the
    fields in dispute by their Chinese names.
    """
    found = repo_index.disputes(state, repo, result.region, result.game_build).get(result.code_sha256, {})
    fields: dict = {}
    for name in repo_index.DISPUTE_FIELDS:
        for rival in found.get(name, ()):
            fields.setdefault(rival, []).append(DISPUTE_FIELD_NAMES[name])
    published = {entry["code_sha256"]: entry for entry in state.entries}
    conflicts, room = [], MAX_RIVAL_ISSUES_TOTAL
    for rival in sorted(fields, key=lambda sha: (-published[sha]["submitters"],
                                                 repo_index.parse_stamp(published[sha]["first_published_at"]), sha)):
        issues = sorted({row["issue"] for row in state.submissions
                         if row["code_sha256"] == rival and _positive_int(row["issue"]) and row["issue"] != result.issue})
        issues = issues[:min(MAX_RIVAL_ISSUES, room)]
        room -= len(issues)
        conflicts.append({"code": rival[:12], "issues": issues, "fields": fields[rival]})
    return tuple(conflicts)


def _emit(out: str, result: Any) -> None:
    directory = Path(out)
    directory.mkdir(parents=True, exist_ok=True)
    data = result.to_json()
    # A notice left from an earlier decision in the same directory must never be posted for this one.
    for stale in directory.glob("conflict-*.md"):
        stale.unlink()
    (directory / "result.json").write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    (directory / "comment.md").write_text(data["comment"], encoding="utf-8", newline="\n")
    if isinstance(result, Result) and result.issue is not None:
        for number in result.conflict_issues():
            (directory / ("conflict-%d.md" % number)).write_text(
                compose_conflict_notice(result, number), encoding="utf-8", newline="\n")
    print(json.dumps(data, ensure_ascii=True, separators=(",", ":")))


def _decide(args: argparse.Namespace, commit: str | None) -> tuple:
    _, event = _load_json(args.event)
    _, account = _load_json(args.account)
    # An unreadable --live file loads as None, which _issue_now reads as "not open": never as "use the event".
    live = FROM_EVENT if args.live is None else _load_json(args.live)[1]
    return evaluate(Path(args.repo), event, account, _now(args.now), commit, live)


def _code_file_holds(repo: Path, relative: str, code_sha256: str) -> bool | None:
    """True when the file holds this code, False when it holds another, None when there is no file."""
    target = repo / relative
    if not target.is_file():
        return None
    return sharecode.decode(target.read_bytes().decode("utf-8", "replace")).code_sha256 == code_sha256


def _held_only_by_revoked(repo: Path, relative: str) -> bool:
    """True when index.json lists this code path, and only for revoked codes: its file may be replaced.

    A file nothing in the index accounts for still needs a maintainer, as before.
    """
    holders = [entry for entry in repo_index.load(repo).entries if entry["path"] == relative]
    return bool(holders) and all(entry["revoked"] for entry in holders)


def command_check(args: argparse.Namespace) -> int:
    result, outcome, code = _decide(args, None)
    if result.status == PUBLISHED:
        repo = Path(args.repo)
        held = _code_file_holds(repo, outcome.new_code_path, outcome.code_sha256)
        if held is False and not _held_only_by_revoked(repo, outcome.new_code_path):
            result = replace(result, status=ERROR, reason=repo_index.PATH_COLLISION)
        elif held is not True:
            target = repo / outcome.new_code_path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(code.encode("ascii"))
    _emit(args.out, result)
    return 0


def command_update_index(args: argparse.Namespace) -> int:
    if args.expect == PUBLISHED and not repo_index.is_commit(args.commit):
        raise UsageError("--expect published needs --commit <full commit id>")
    result, outcome, _ = _decide(args, args.commit if args.expect == PUBLISHED else None)
    if result.status != args.expect:
        _emit(args.out, replace(result, status=ERROR, reason=UNEXPECTED_STATUS))
        return 3
    repo = Path(args.repo)
    if result.status == PUBLISHED and _code_file_holds(repo, outcome.new_code_path, outcome.code_sha256) is not True:
        _emit(args.out, replace(result, status=ERROR, reason=CODE_FILE_MISSING))
        return 3
    written = _with_marks(repo, outcome.index, result.region, result.game_build)
    repo_index.write_files(repo, written)
    _emit(args.out, replace(result, conflicts=_rival_conflicts(repo, written, result)))
    return 0


def command_push_failed(args: argparse.Namespace) -> int:
    ok, previous = _load_json(str(Path(args.out) / "result.json"))
    number = previous.get("issue") if ok and isinstance(previous, dict) and _positive_int(previous.get("issue")) else None
    _emit(args.out, Result(ERROR, PUSH_FAILED, issue=number))
    return 0


_FIELD_CHECKS = {
    "status": lambda value: value in STATUSES,
    "label": lambda value: value in ("", LABEL_PUBLISHED, LABEL_REJECTED, LABEL_MAINTAINER),
    "labels": lambda value: value in ("", REPORT_LABELS),
    "close_reason": lambda value: value in ("", CLOSE_COMPLETED, CLOSE_NOT_PLANNED),
    "file": lambda value: value == "" or _CODE_PATH.fullmatch(value) is not None,
    "code_commit_message": lambda value: value == "" or _COMMIT_MESSAGE.fullmatch(value) is not None,
    "index_commit_message": lambda value: value == "" or _COMMIT_MESSAGE.fullmatch(value) is not None,
    "conflict_issues": lambda value: value == "" or all(_ISSUE_NUMBER.fullmatch(token) for token in value.split(" ")),
    "conflict_label": lambda value: value in ("", LABEL_CONFLICTING),
}


def _out(text: str) -> None:
    """One line for the shell to capture, always ending in a bare LF (Windows would otherwise add CR)."""
    buffer = getattr(sys.stdout, "buffer", None)
    if buffer is None:
        sys.stdout.write(text + "\n")
        return
    sys.stdout.flush()
    buffer.write((text + "\n").encode("utf-8"))
    buffer.flush()


def command_field(args: argparse.Namespace) -> int:
    ok, data = _load_json(str(Path(args.out) / "result.json"))
    if not ok or not isinstance(data, dict):
        raise UsageError("no readable result.json in --out")
    value = data.get(args.name)
    value = "" if value is None else value
    if not isinstance(value, str) or not _FIELD_CHECKS[args.name](value):
        raise UsageError("result.json field %s is not an allowed value" % args.name)
    _out(value)
    return 0


def command_event_field(args: argparse.Namespace) -> int:
    ok, event = _load_json(args.event)
    issue = event.get("issue") if ok and isinstance(event, dict) else None
    if not isinstance(issue, dict):
        return 3
    if args.name == "number":
        if not _positive_int(issue.get("number")):
            return 3
        _out(str(issue["number"]))
        return 0
    if args.live is not None:
        _, live = _load_json(args.live)
        submitted, stop = _read_issue(event, live)
        if stop is not None:
            return 3
        if _LOGIN.fullmatch(submitted.login) is None:
            return 3
        _out(submitted.login)
        return 0
    user = issue.get("user")
    login = user.get("login") if isinstance(user, dict) else None
    if not isinstance(login, str) or _LOGIN.fullmatch(login) is None:
        return 3
    _out(login)
    return 0


def _unchanged_view(original: Any, live: Any) -> Any:
    """What ``unchanged`` compares for one read of the Issue; None when it cannot be compared.

    A submission is the author and contents ``_read_issue`` reads. An Issue refused for its format
    (COMMUNITY_FORMAT) holds no submission but is still answered once and closed, so its raw title, body,
    author and labels stand in. Any other stop (closed, already answered, unreadable) is never comparable.
    """
    submitted, stop = _read_issue({"issue": original}, live)
    if stop is None:
        return submitted
    if stop.status != REFUSED:
        return None
    user = live.get("user") if isinstance(live.get("user"), dict) else {}
    return (stop.reason, live.get("title"), live.get("body"), user.get("id"), user.get("login"),
            sorted(_label_names(live)))


def command_unchanged(args: argparse.Namespace) -> int:
    """Guard a pending push/reply with a fresh Issue, without interpreting shell input.

    Before a comment, updated_at catches even an edit-and-restore. After our own comment it changes
    legitimately, so compare the complete submitted contents instead. These separate Issue-fetch,
    git-push and Issue-close operations do not perform an atomic comparison against a concurrent
    edit; each mutation still needs this guard.
    """
    _, original = _load_json(args.issue)
    _, current = _load_json(args.live)
    before, after = _unchanged_view(original, original), _unchanged_view(original, current)
    if before is None or after is None or before != after:
        return 1
    if not args.after_comment and original["updated_at"] != current["updated_at"]:
        return 1
    return 0


def _json_values(text: str) -> Iterator:
    """Every JSON value in a text: `gh api --paginate` prints one array per page, back to back."""
    decoder = json.JSONDecoder()
    position = 0
    while True:
        while position < len(text) and text[position] in " \t\r\n":
            position += 1
        if position >= len(text):
            return
        value, position = decoder.raw_decode(text, position)
        yield value


def _is_pending(item: Any) -> bool:
    # A share-calibration Issue in the community format is listed too: the workflow starts no event job for a
    # body that carries the community marker, so the sweep is what answers it (refused and closed, see _read_issue).
    return (
        isinstance(item, dict) and _positive_int(item.get("number")) and item.get("state") == "open"
        and "pull_request" not in item and SUBMISSION_LABEL in _label_names(item)
        and not (_label_names(item) & ANSWER_LABELS)
    )


def command_pending(args: argparse.Namespace) -> int:
    # This used to read the whole file, the one input that escaped the MAX_INPUT_BYTES cap
    # _load_json applies to every other one. sweep_issues.sh hands it the `gh api --paginate`
    # listing of every open share-calibration issue, bodies included (65536 characters each), so
    # a patch day - or someone opening maximum-length issues on purpose - can grow open.json to
    # hundreds of megabytes and drag the sweep job into its 60 minute timeout. Reading one byte
    # past the cap is enough to tell that it is over it, without holding the rest in memory.
    try:
        with Path(args.issues).open("rb") as handle:
            data = handle.read(MAX_INPUT_BYTES + 1)
    except OSError as error:
        raise UsageError("cannot read the issue list: " + type(error).__name__) from error
    # An oversized listing is a repository-side problem a maintainer has to look at, not
    # something to quietly truncate into a short pending list: stop, and let the sweep job fail.
    if len(data) > MAX_INPUT_BYTES:
        raise UsageError("the issue list is over the %d byte limit; a maintainer has to look at "
                         "the open share-calibration issues" % MAX_INPUT_BYTES)
    try:
        values = list(_json_values(data.decode("utf-8")))
    except (UnicodeDecodeError, ValueError) as error:
        raise UsageError("cannot read the issue list: " + type(error).__name__) from error
    numbers = set()
    for value in values:
        for item in value if isinstance(value, list) else [value]:
            if _is_pending(item):
                numbers.add(item["number"])
    for number in sorted(numbers)[:MAX_PENDING]:
        _out(str(number))
    return 0


def command_wrap_event(args: argparse.Namespace) -> int:
    ok, issue = _load_json(args.issue)
    if not ok or not isinstance(issue, dict) or not _positive_int(issue.get("number")):
        raise UsageError("not a REST issue object")
    Path(args.out).write_text(json.dumps({"action": "sweep", "issue": issue}, ensure_ascii=False), encoding="utf-8")
    return 0


def command_report(args: argparse.Namespace) -> int:
    _, event = _load_json(args.event)
    _, live = _load_json(args.live)
    _emit(args.out, evaluate_report(event, live))
    return 0


def command_revoke(args: argparse.Namespace) -> int:
    repo = Path(args.repo)
    state = repo_index.load(repo)
    try:
        updated = repo_index.revoke(state, args.code_sha256)
    except KeyError as error:
        raise UsageError("index.json does not list that code") from error
    revoked = next(entry for entry in updated.entries if entry["code_sha256"] == args.code_sha256)
    repo_index.write_files(repo, _with_marks(repo, updated, revoked["region"], revoked["game_build"]))
    print(json.dumps({"revoked": args.code_sha256}))
    return 0


def command_remark(args: argparse.Namespace) -> int:
    """Recomputes the marks of every (region, build) in index.json, or of the ones named, and writes the files.

    A one-off backfill: publication and revocation recompute the marks of their own build, so an entry
    nothing has touched since the marks changed meaning keeps what it had. A build whose new marks would
    take the index past the client's byte cap gets what ``_fit_marks`` leaves room for (its ``conflicting``
    without ``shape_prior``, or else the marks it had) and is listed under ``dropped`` with what it ``kept``;
    the index is never refused. A named build index.json does not list is a usage error, and nothing is written.
    """
    regions, builds = args.region or [], args.build or []
    if len(regions) != len(builds):
        raise UsageError("name every build with its region: --region <CN|TC|GLOBAL> --build <build>, repeated")
    repo = Path(args.repo)
    state = repo_index.load(repo)
    listed = sorted({(entry["region"], entry["game_build"]) for entry in state.entries})
    named = list(dict.fromkeys(zip(regions, builds)))
    for region, build in named:
        if (region, build) not in listed:
            raise UsageError("index.json lists no build %s for %s; nothing was written" % (build, region))
    marked, dropped = state, []
    for region, build in named or listed:
        candidate = repo_index.update_marks(marked, repo, region, build, log=_note)
        marked, kept = _fit_marks(marked, candidate, region, (build,))
        if kept != ALL_MARKS:
            _note("the marks of %s %s would not fit the index; kept %s" % (region, build, kept))
            dropped.append({"region": region, "game_build": build, "kept": kept})
    repo_index.write_files(repo, marked)
    print(json.dumps({
        "recomputed": [{"region": region, "game_build": build} for region, build in named or listed],
        "changed": sum(1 for before, after in zip(state.entries, marked.entries) if before != after),
        "dropped": dropped,
    }))
    return 0


def _remark_after_prune(repo: Path, pruned: repo_index.Index, region: str, removed: Any) -> repo_index.Index:
    """``pruned`` with the marks of the region's remaining builds dated after a removed one recomputed.

    Their ``shape_prior`` may have rested on a removed build, which no longer exists for anybody to check.
    """
    dates = [repo_index.build_date(build) for _, build in removed if repo_index.build_date(build) is not None]
    if not dates:
        return pruned
    first = min(dates)

    def later(entry: Any) -> bool:
        date = repo_index.build_date(entry["game_build"])
        return entry["region"] == region and date is not None and date > first

    for build in sorted({entry["game_build"] for entry in pruned.entries if later(entry)}):
        candidate = repo_index.update_marks(pruned, repo, region, build, log=_note)
        pruned, kept = _fit_marks(pruned, candidate, region, (build,))
        if kept != ALL_MARKS:
            _note("the marks of %s %s would not fit the index; kept %s" % (region, build, kept))
    return pruned


def command_restore(args: argparse.Namespace) -> int:
    repo = Path(args.repo)
    state = repo_index.load(repo)
    entry = next((entry for entry in state.entries if entry["code_sha256"] == args.code_sha256), None)
    if entry is None:
        raise UsageError("index.json does not list that code")
    # A revoked code's file name may have been taken over since; what is restored must be this code.
    if repo_index.code_payload(repo, entry) is None:
        raise UsageError("the code file at %s is missing or is no longer that code" % entry["path"])
    try:
        updated = repo_index.restore(state, args.code_sha256)
    except ValueError as error:
        raise UsageError("another code in use holds the same file name") from error
    repo_index.write_files(repo, _with_marks(repo, updated, entry["region"], entry["game_build"]))
    print(json.dumps({"restored": args.code_sha256}))
    return 0


def command_lift(args: argparse.Namespace) -> int:
    repo = Path(args.repo)
    state = repo_index.load(repo)
    try:
        updated = repo_index.lift_hold(state, args.region, args.build, args.account)
    except KeyError as error:
        raise UsageError("submissions.json holds no revoked code for that account, region and build") from error
    repo_index.write_files(repo, _with_marks(repo, updated, args.region, args.build))
    print(json.dumps({"lifted": args.account, "region": args.region, "game_build": args.build}))
    return 0


def command_prune(args: argparse.Namespace) -> int:
    repo = Path(args.repo)
    state = repo_index.load(repo)
    try:
        pruned, removed = repo_index.prune(state, args.region, args.build)
    except KeyError as error:
        raise UsageError("index.json and submissions.json list no build %s for %s; nothing was removed"
                         % (error.args[0], args.region)) from error
    builds = set(removed)
    gone = sorted({entry["path"] for entry in state.entries if (entry["region"], entry["game_build"]) in builds})
    # The plan is printed first, and without --apply it is all that happens, so the maintainer reads what
    # goes before anything does.
    print(json.dumps({
        "applied": args.apply,
        "removed": [{"region": region, "game_build": build} for region, build in removed],
        "entries": len(state.entries) - len(pruned.entries),
        "submissions": len(state.submissions) - len(pruned.submissions),
        "files": gone,
    }))
    if not args.apply:
        return 0
    repo_index.write_files(repo, _remark_after_prune(repo, pruned, args.region, removed))
    # The paths come from entries read_index accepted, so each is <cn|tc|global>/<build>/<12 hex>.mrc and
    # stays inside the checkout. Git history keeps every file, and clients download codes by commit.
    for relative in gone:
        (repo / relative).unlink(missing_ok=True)
    for directory in sorted({(repo / relative).parent for relative in gone}):
        if directory.is_dir() and not any(directory.iterdir()):
            directory.rmdir()
    return 0


def _load_evidence(repo: Path) -> dict:
    try:
        return evidence.load_ledger(repo)
    except evidence.EvidenceError as error:
        raise UsageError("evidence-ledger.json does not load (%s); nothing was written" % error) from error


def _write_evidence(repo: Path, ledger: dict) -> None:
    """Writes the evidence ledger and index.json with the quarantine hints derived from it, as the evidence
    workflow does. The index is checked first, so an index that would be refused leaves both files as they were."""
    state = repo_index.load(repo)
    files = repo_index.dump(replace(state, entries=evidence.apply_hints(state.entries, ledger)))
    (repo / evidence.LEDGER_FILE).write_bytes(evidence.canonical(ledger) + b"\n")
    for name, data in files.items():
        (repo / name).write_bytes(data)


def command_evidence_lift(args: argparse.Namespace) -> int:
    if not repo_index.is_sha256(args.candidate):
        raise UsageError("name the candidate by its 64-hex key under \"candidates\" in evidence-ledger.json")
    repo = Path(args.repo)
    try:
        lifted, fields = evidence.lift(_load_evidence(repo), args.candidate)
    except KeyError as error:
        raise UsageError("evidence-ledger.json holds no quarantined candidate %s; nothing was written" % args.candidate) from error
    _write_evidence(repo, lifted)
    scope = lifted["candidates"][args.candidate]["scope"]
    print(json.dumps({"lifted": args.candidate, "fields": fields, "region": scope["region"],
                      "game_build": scope["game_build"], "code_sha256": scope["code_sha256"]}))
    return 0


def command_evidence_compact(args: argparse.Namespace) -> int:
    repo = Path(args.repo)
    ledger = _load_evidence(repo)
    live = {(entry["region"], entry["game_build"], entry["code_sha256"])
            for entry in repo_index.load(repo).entries if not entry["revoked"]}
    compacted, removed = evidence.compact(ledger, live)
    # The counts are printed first, and without --apply they are all that happens.
    print(json.dumps({"applied": args.apply, "removed": removed}))
    if args.apply and compacted != ledger:
        _write_evidence(repo, compacted)
    return 0


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="publish.py", description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)

    def decision(name: str) -> argparse.ArgumentParser:
        sub = commands.add_parser(name)
        sub.add_argument("--repo", required=True, help="root of the calibration repository checkout")
        sub.add_argument("--event", required=True, help="path of the GitHub issues event JSON")
        sub.add_argument("--account", required=True, help="path of `gh api users/<login>` output")
        sub.add_argument("--live", help="path of a full REST Issue JSON; default: the event's Issue")
        sub.add_argument("--out", required=True, help="directory for result.json and comment.md")
        sub.add_argument("--now", help="UTC time to decide at (tests); default: the clock")
        return sub

    decision("check").set_defaults(run=command_check)
    update = decision("update-index")
    update.add_argument("--expect", required=True, choices=(PUBLISHED, ADDED))
    update.add_argument("--commit", help="commit that added the new code file")
    update.set_defaults(run=command_update_index)

    failed = commands.add_parser("push-failed")
    failed.add_argument("--out", required=True)
    failed.set_defaults(run=command_push_failed)

    field = commands.add_parser("field")
    field.add_argument("--out", required=True)
    field.add_argument("--name", required=True, choices=sorted(_FIELD_CHECKS))
    field.set_defaults(run=command_field)

    event_field = commands.add_parser("event-field")
    event_field.add_argument("--event", required=True)
    event_field.add_argument("--live", help="full REST Issue JSON used for the current author")
    event_field.add_argument("--name", required=True, choices=("number", "login"))
    event_field.set_defaults(run=command_event_field)

    unchanged = commands.add_parser("unchanged")
    unchanged.add_argument("--issue", required=True, help="REST Issue snapshot used for the decision")
    unchanged.add_argument("--live", required=True, help="fresh REST Issue JSON")
    unchanged.add_argument("--after-comment", action="store_true", help="ignore our comment's updated_at change")
    unchanged.set_defaults(run=command_unchanged)

    pending = commands.add_parser("pending")
    pending.add_argument("--issues", required=True)
    pending.set_defaults(run=command_pending)

    report = commands.add_parser("report")
    report.add_argument("--event", required=True, help="path of the GitHub issues event JSON")
    report.add_argument("--live", required=True, help="path of `gh issue view --json state,labels` output")
    report.add_argument("--out", required=True, help="directory for result.json and comment.md")
    report.set_defaults(run=command_report)

    wrap = commands.add_parser("wrap-event")
    wrap.add_argument("--issue", required=True)
    wrap.add_argument("--out", required=True)
    wrap.set_defaults(run=command_wrap_event)

    revoke = commands.add_parser("revoke")
    revoke.add_argument("--repo", required=True)
    revoke.add_argument("--code-sha256", required=True)
    revoke.set_defaults(run=command_revoke)

    restore = commands.add_parser("restore")
    restore.add_argument("--repo", required=True)
    restore.add_argument("--code-sha256", required=True)
    restore.set_defaults(run=command_restore)

    remark = commands.add_parser("remark")
    remark.add_argument("--repo", required=True)
    remark.add_argument("--region", action="append", choices=("CN", "GLOBAL", "TC"),
                        help="the region of a build to recompute; repeatable, each with its --build")
    remark.add_argument("--build", action="append",
                        help="a client build to recompute; repeatable; default: every build index.json lists")
    remark.set_defaults(run=command_remark)

    lift = commands.add_parser("lift")
    lift.add_argument("--repo", required=True)
    lift.add_argument("--account", required=True, help="the account as submissions.json names it: id:<number>")
    lift.add_argument("--region", required=True, help="CN, TC or GLOBAL")
    lift.add_argument("--build", required=True, help="the client build the hold is for")
    lift.set_defaults(run=command_lift)

    prune = commands.add_parser("prune")
    prune.add_argument("--repo", required=True)
    prune.add_argument("--region", required=True, choices=("CN", "GLOBAL", "TC"), help="the region the builds belong to")
    prune.add_argument("--build", required=True, action="append",
                       help="a client build to take out, with its entries, ledger rows and code files; repeatable")
    prune.add_argument("--apply", action="store_true",
                       help="write the change; without it, only print what would be removed")
    prune.set_defaults(run=command_prune)

    evidence_commands = commands.add_parser("evidence").add_subparsers(dest="evidence_command", required=True)
    evidence_lift = evidence_commands.add_parser("lift")
    evidence_lift.add_argument("--repo", required=True)
    evidence_lift.add_argument("candidate", help="the candidate's 64-hex key under \"candidates\" in evidence-ledger.json")
    evidence_lift.set_defaults(run=command_evidence_lift)
    evidence_compact = evidence_commands.add_parser("compact")
    evidence_compact.add_argument("--repo", required=True)
    evidence_compact.add_argument("--apply", action="store_true",
                                  help="write the change; without it, only print how many rows would be removed")
    evidence_compact.set_defaults(run=command_evidence_compact)
    return parser


def main(argv: list | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        return args.run(args)
    except UsageError as error:
        print("publish.py: " + str(error), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
