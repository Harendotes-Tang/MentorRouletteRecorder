#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Static hard-boundary checker for the MentorRecorder repository.

This script enforces the non-negotiable behavioural boundary described in
``docs/privacy-boundary.md``: the software passively observes local network
traffic and does nothing else to the game or to the network.

Design notes
------------
*   The forbidden patterns live in ``rules.json`` next to this file, never in
    this source file, so that the checker itself contains no literal match.
*   The directory holding this script is excluded from the scan for the same
    reason, by its exact path (``exclude_paths``). Only directories that can never
    hold a source file of ours (``.git``, ``__pycache__``, ...) are skipped by name
    wherever they appear (``exclude_dir_names``); a ``build/`` or ``packages/``
    inside ``src/`` is scanned like any other directory. Build output
    (``exclude_output_dir_names``: ``bin``, ``obj``) is skipped only directly beside
    an outermost ``.csproj``. A nested project does not narrow its parent's SDK
    compile glob: a ``.cs`` in a ``bin/`` or ``obj/`` deeper down is still source.
*   A source line may opt out of ONE rule by carrying the allow marker declared
    in ``rules.json`` in the form ``<marker>(<RULE-ID>): <reason>``, for example
    ``BOUNDARY-ALLOW(INJ-008): named only to say why it is not used``. The marker
    lifts one hit of that rule on that line and nothing else; a bare marker, one
    without a reason (another marker is not a reason), or one naming another rule
    lifts nothing, and a marker naming a rule id ``rules.json`` does not declare
    makes the run fail (exit 2). Every marker must also be pinned in
    ``allow_markers`` by file, rule and the exact text of the hit it lifts: a
    marker lifts that hit only when it is the rule's one hit on the line, so a
    second hit added to a marked line, or a different one, is reported. A pattern
    anchored at the start of the line yields one hit per line at most, so every
    entry of the rule is matched again with the lifted hit blanked out, and what
    that finds is a second hit too. An
    unpinned marker lifts nothing, and an unpinned marker, one whose line does not
    hold exactly its pinned hit, a pinned one the scan does not find and one that
    lifts no hit on its line each fail the run. Every honoured marker is listed,
    with the text it lifted, in both the text and the JSON output. The escape
    hatch exists for code whose purpose is to *enforce* the boundary, and for a
    file's single hit that is not the forbidden thing at all (a doc comment naming
    a format, a record's ``ExitCode``).
    A pin may also say ``"in_comment": true``: its marker then lifts the hit only
    when the hit lies inside a comment on its line (after ``//`` or inside ``/* */``
    in C-family files and Inno Setup Pascal, after ``#`` in the others, or after
    ``<!--``; an opener inside a quoted string or a closed block comment does not
    count), so a pin written for a doc comment
    cannot be moved onto a real member access in the same file.
*   A rule entry with ``only_extensions`` applies to those file types only, so a
    pattern written for one language's syntax (a shell command at command
    position) is not matched against another language's prose.
*   A rule entry with ``ignore_case_extensions`` is matched without regard to letter
    case in those file types: PowerShell, batch files, workflow scripts and Inno
    Setup Pascal resolve type, member and COM names case-insensitively, while C#,
    C++ and Python (``Popen.kill()``) do not, so the pattern as written keeps its
    case everywhere else.
*   A rule may also name the files it does not apply to: ``allow_paths`` lists
    repository-relative, forward-slash file paths matched exactly, and
    ``allow_path_prefixes`` lists directory prefixes that must end in ``/``.
    Neither matches by file or directory name alone, each lifts only its own
    rule, and a malformed entry makes the rules file unusable (exit 2) rather
    than allowing more than it says. Every allowance is explained in
    ``docs/privacy-boundary.md``. An ``allow_paths`` entry that is not a file
    this scan read, and an ``allow_path_prefixes`` entry that is not a directory,
    fail the run (exit 2): an allowance left behind by a moved or deleted file
    would otherwise exempt whatever file is created at that path next.
*   ``qml_plain_text`` (optional) names one more check, of QML structure rather
    than of lines: under its ``path_prefix`` every ``Text`` or ``Label`` - or a
    component file there whose root is one - whose ``text`` is bound to anything
    but a string constant (or ``qsTr`` of one) must also set ``textFormat:
    Text.PlainText``, so imported, remote or typed text is never rendered as rich
    text; and every text item, ``TextEdit`` and ``TextArea`` included, that renders
    a rich format (anything but exactly ``PlainText`` or ``AutoText``) must say why
    with a ``// markup: <reason>`` comment on its ``text:`` line (audit 2026-12-06,
    N2-1). The text set through a ``property alias``, ``PropertyChanges`` or
    ``Binding`` counts too. ``qml_text.py`` holds the parser and lists exactly what
    it reads. The prefix must exist and hold at least one ``.qml`` file, or the run
    fails (exit 2). ``markup_exempt_prefixes`` may name directories inside the prefix,
    each with its reason, where a rich format needs no marker (a vendored copy that
    cannot carry this project's comments); unformatted bindings are still reported
    there, and an exemption whose directory is gone or that lifts nothing fails the
    run (exit 2).
*   ``qml_arg_chain`` (optional) names a check of the same kind: under its
    ``path_prefix`` no ``.qml`` or ``.js`` file may chain ``.arg(a).arg(b)``, since every
    call substitutes again in what the calls before it produced; Qt 6.12's
    ``.arg(a, b)`` substitutes once (``qml_text.chained_arg_lines``). ``exclude_prefixes``
    names directories inside the prefix, each with its reason, that are not read (a
    vendored copy that must still run on an older Qt). A prefix that is gone or holds no
    such file, and an exclusion whose directory is gone, fail the run (exit 2).
*   One rule id may be declared more than once when each entry names a
    different ``variant``: the entries share the id violations are reported
    under, but each has its own pattern and its own allowances, so a file
    allowed one host fragment is still refused the other (NET-007).
*   A scan that could not look at everything it was asked to fails rather than
    passes: a candidate file that cannot be stat-ed or read, one over
    ``max_file_bytes``, one holding NUL bytes (UTF-16 or binary, which the
    UTF-8 reader would see as noise), a directory that cannot be listed, a
    configured scan root, scan file or exclusion that does not exist as written,
    a symbolic link or junction to a directory inside a scan root, and a run that
    scanned no file at all each end the run with exit 2.
*   Every file under a scan root must be of a type the scan reads (``include_extensions``)
    or be known not to be code: its suffix in ``non_code_extensions`` or, for a file
    without a suffix, its name in ``non_code_names``. Any other file - a ``.c``, ``.inl``
    or ``.pyw`` beside the sources - ends the run with exit 2 instead of escaping every
    rule unread (review 2026-12-16, M21).

Exit codes
----------
0   no violation found
1   at least one violation found
2   the checker could not run, or could not read every candidate file (bad
    rules file, unreadable or oversize file, nothing scanned, ...)

Usage
-----
    python tools/static-boundary-check/check.py [--root <repo-root>] [--json]
"""

from __future__ import annotations

import argparse
import json
import os
import re
import stat
import sys
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Sequence

import qml_text

RULES_FILENAME = "rules.json"
# A directory holding a file with this suffix is a .NET project; its exclude_output_dir_names
# children are the build output the SDK leaves out of its default item globs.
PROJECT_FILE_SUFFIX = ".csproj"
EXIT_OK = 0
EXIT_VIOLATION = 1
EXIT_ERROR = 2


class RulesError(Exception):
    """Raised when the rules file is missing or malformed."""


@dataclass(frozen=True)
class Rule:
    identifier: str
    category: str
    message: str
    regex: "re.Pattern[str]"
    # Repository-relative, forward-slash file paths this rule does not apply to. Exact
    # match only: a file of the same name anywhere else is still checked.
    allow_paths: frozenset[str] = frozenset()
    # Repository-relative directory prefixes, each ending in "/", this rule does not apply
    # under. Separate from allow_paths so a whole-directory allowance always reads as one.
    allow_path_prefixes: tuple[str, ...] = ()
    # Distinguishes several entries of one rule id, each with its own pattern and its own
    # allowances. Empty for a rule declared once.
    variant: str = ""
    # When not empty, the only file extensions (as path.suffix.lower() gives them) the rule
    # applies to: a pattern written for one language's syntax, such as a shell command at
    # command position, is not matched against prose in another.
    only_extensions: frozenset[str] = frozenset()
    # File extensions whose language resolves names without regard to letter case (PowerShell,
    # batch, Inno Setup Pascal): there ``folded``, a case-insensitive copy of ``regex``, is used.
    ignore_case_extensions: frozenset[str] = frozenset()
    folded: "re.Pattern[str] | None" = None

    @property
    def key(self) -> str:
        """``id`` for a rule declared once, ``id/variant`` for one of several entries."""
        return f"{self.identifier}/{self.variant}" if self.variant else self.identifier

    def regex_for(self, relative: str) -> "re.Pattern[str]":
        """The pattern to match ``relative`` with: the case-insensitive copy in a file type listed
        in ``ignore_case_extensions``, the pattern as written everywhere else."""
        if self.folded is not None and Path(relative).suffix.lower() in self.ignore_case_extensions:
            return self.folded
        return self.regex

    def applies_to(self, relative: str) -> bool:
        """True unless ``relative`` (repository-relative, forward slashes) is allowed."""
        if self.only_extensions and Path(relative).suffix.lower() not in self.only_extensions:
            return False
        if relative in self.allow_paths:
            return False
        return not any(relative.startswith(prefix) for prefix in self.allow_path_prefixes)


_PATH_SEGMENT = re.compile(r"^[A-Za-z0-9._-]+$")
_VARIANT = re.compile(r"^[a-z0-9][a-z0-9-]{0,39}$")
# A scanned extension as path.suffix.lower() produces it: one leading dot, lower case.
_EXTENSION = re.compile(r"^\.[a-z0-9]+$")


def marker_regex(allow_marker: str) -> "re.Pattern[str]":
    """``<marker>(<RULE-ID>): <reason>``; the reason runs to the next marker or the line end.

    A bare marker, or one with nothing after the colon, does not match and so lifts nothing.
    The reason may not begin with another marker: ``<marker>(A):<marker>(B): text`` gives A no
    reason at all (so A lifts nothing), and B its own.
    """
    escaped = re.escape(allow_marker)
    return re.compile(
        escaped + r"\((?P<rule>[^()\s]+)\):[ \t]*(?P<reason>(?!" + escaped + r"\()[^ \t].*?)[ \t]*"
        r"(?=" + escaped + r"\(|$)"
    )


def check_relative_path(owner: str, value: object, directory: bool) -> str:
    """``value`` as a repository-relative, forward-slash path, or RulesError.

    No ``.`` or ``..`` segment, no backslash, no leading ``/``. A directory must end in ``/``,
    so that ``tools/shared-calibration/`` can never match ``tools/shared-calibration-old/``;
    a file must not.
    """
    if not isinstance(value, str):
        raise RulesError(f"{owner}: {value!r} is not a string")
    if directory != value.endswith("/"):
        shape = "end with '/'" if directory else "name a file, not end with '/'"
        raise RulesError(f"{owner}: {value!r} must {shape}")
    body = value[:-1] if directory else value
    segments = body.split("/")
    if not body or any(
        segment in (".", "..") or not _PATH_SEGMENT.match(segment) for segment in segments
    ):
        raise RulesError(f"{owner}: {value!r} is not a repository-relative forward-slash path")
    return value


def read_allowances(identifier: str, entry: dict, key: str, directory: bool) -> tuple[str, ...]:
    """Read ``allow_paths`` (files) or ``allow_path_prefixes`` (directories) of one rule.

    Every entry must be a repository-relative path (see ``check_relative_path``). Anything
    else makes the rules file unusable rather than silently allowing too much.
    """
    raw = entry.get(key, [])
    if not isinstance(raw, list):
        raise RulesError(f"rule {identifier}: '{key}' must be an array of strings")
    return tuple(
        check_relative_path(f"rule {identifier}: {key} entry", value, directory) for value in raw
    )


@dataclass(frozen=True)
class Violation:
    path: Path
    line_number: int
    rule: Rule
    line: str

    def format_text(self, root: Path) -> str:
        try:
            shown = self.path.relative_to(root).as_posix()
        except ValueError:
            shown = self.path.as_posix()
        return (
            f"{shown}:{self.line_number}: [{self.rule.identifier}] "
            f"{self.rule.message}\n"
            f"    | {self.line.strip()[:200]}"
        )

    def to_dict(self, root: Path) -> dict:
        try:
            shown = self.path.relative_to(root).as_posix()
        except ValueError:
            shown = self.path.as_posix()
        return {
            "file": shown,
            "line": self.line_number,
            "rule_id": self.rule.identifier,
            "rule_key": self.rule.key,
            "category": self.rule.category,
            "message": self.rule.message,
            "text": self.line.strip()[:200],
        }


@dataclass(frozen=True)
class AllowMarker:
    """One honoured ``<marker>(<RULE-ID>): <reason>`` and the one hit, ``match``, it lifted."""

    path: Path
    line_number: int
    rule_id: str
    reason: str
    match: str
    lifted: int = 1

    def to_dict(self, root: Path) -> dict:
        return {
            "file": relative_path(root, self.path),
            "line": self.line_number,
            "rule_id": self.rule_id,
            "reason": self.reason[:200],
            "match": self.match,
            "lifted": self.lifted,
        }

    def format_text(self, root: Path) -> str:
        return (
            f"  {relative_path(root, self.path)}:{self.line_number}: [{self.rule_id}] "
            f"{self.reason[:200]} (lifted {self.lifted} hit: {self.match!r})"
        )


@dataclass(frozen=True)
class Config:
    allow_marker: str
    marker: "re.Pattern[str]"
    scan_dirs: tuple[str, ...]
    scan_files: tuple[str, ...]
    # Directory names skipped wherever the walk meets them: only names that can never hold a
    # source file of ours (.git, __pycache__, ...). Everything else is excluded by exact path.
    exclude_dir_names: frozenset[str]
    # Build output directory names (bin, obj), skipped only directly beside a .csproj.
    exclude_output_dir_names: frozenset[str]
    # Repository-relative directories, each ending in "/", skipped by exact path. Each must
    # exist as written and lie inside a scan root without swallowing one.
    exclude_paths: tuple[str, ...]
    include_extensions: frozenset[str]
    max_file_bytes: int
    rules: tuple[Rule, ...]
    # The files under a scan root known not to be code, by suffix and, for a file without one, by
    # name; any other file whose suffix is not in include_extensions fails the run.
    non_code_extensions: frozenset[str] = frozenset()
    non_code_names: frozenset[str] = frozenset()
    # (file, rule id, matched text) of every allow marker the repository is expected to carry, one
    # entry per marker. A marker not listed here lifts nothing and fails the run.
    pinned_markers: tuple[tuple[str, str, str], ...] = ()
    # The pins above that say "in_comment": their markers lift a hit only inside a comment.
    comment_pins: frozenset[tuple[str, str, str]] = frozenset()
    # The QML text-format check (qml_text.py) and the directory, ending in "/", it reads .qml
    # files under; None when rules.json declares no such check.
    qml_text_rule: Rule | None = None
    qml_text_prefix: str = ""
    # (directory, reason) of every markup_exempt_prefixes entry: under it a rich format needs no
    # "// markup:" reason.
    qml_markup_exempt: tuple[tuple[str, str], ...] = ()
    # The chained-arg() check (TXT-002, qml_text.chained_arg_lines): its rule, the directory it
    # reads .qml and .js files under, and the (directory, reason) of every exclude_prefixes entry.
    arg_chain_rule: Rule | None = None
    arg_chain_prefix: str = ""
    arg_chain_excluded: tuple[tuple[str, str], ...] = ()


def load_config(rules_path: Path) -> Config:
    """Read and validate ``rules.json``."""
    if not rules_path.is_file():
        raise RulesError(f"rules file not found: {rules_path}")
    try:
        raw = json.loads(rules_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise RulesError(f"cannot parse {rules_path}: {exc}") from exc

    if not isinstance(raw, dict):
        raise RulesError("rules file must contain a JSON object")

    raw_rules = raw.get("rules")
    if not isinstance(raw_rules, list) or not raw_rules:
        raise RulesError("rules file must declare a non-empty 'rules' array")
    include_extensions = read_include_extensions(raw)
    non_code_extensions, non_code_names = read_non_code(raw, include_extensions)

    rules: list[Rule] = []
    seen: set[str] = set()
    for index, entry in enumerate(raw_rules):
        if not isinstance(entry, dict):
            raise RulesError(f"rules[{index}] must be an object")
        identifier = str(entry.get("id", "")).strip()
        pattern = entry.get("pattern")
        if not identifier:
            raise RulesError(f"rules[{index}] is missing 'id'")
        variant = entry.get("variant", "")
        if not isinstance(variant, str) or (variant and not _VARIANT.match(variant)):
            raise RulesError(
                f"rule {identifier}: 'variant' must be a short lower-case token, got {variant!r}"
            )
        key = f"{identifier}/{variant}" if variant else identifier
        if key in seen:
            raise RulesError(f"duplicate rule id: {key}")
        seen.add(key)
        if not isinstance(pattern, str) or not pattern:
            raise RulesError(f"rule {identifier} is missing 'pattern'")
        try:
            regex = re.compile(pattern)
        except re.error as exc:
            raise RulesError(f"rule {identifier} has an invalid regex: {exc}") from exc
        only_extensions = read_only_extensions(key, entry, include_extensions)
        ignore_case = read_only_extensions(key, entry, include_extensions, "ignore_case_extensions")
        unreachable = sorted(ignore_case - only_extensions) if only_extensions else []
        if unreachable:
            raise RulesError(f"rule {key}: ignore_case_extensions entry {unreachable[0]!r} is not "
                             "in its only_extensions, so it could never apply")
        rules.append(
            Rule(
                identifier=identifier,
                category=str(entry.get("category", "uncategorized")),
                message=str(entry.get("message", "forbidden pattern")),
                regex=regex,
                allow_paths=frozenset(
                    read_allowances(identifier, entry, "allow_paths", directory=False)
                ),
                allow_path_prefixes=read_allowances(
                    identifier, entry, "allow_path_prefixes", directory=True
                ),
                variant=variant,
                only_extensions=only_extensions,
                ignore_case_extensions=ignore_case,
                folded=re.compile(pattern, re.IGNORECASE) if ignore_case else None,
            )
        )

    # An id declared once and again with a variant would make "the NET-007 rule" ambiguous:
    # every entry of a repeated id must name its variant.
    for rule in rules:
        if not rule.variant and any(
            other.identifier == rule.identifier and other.variant for other in rules
        ):
            raise RulesError(
                f"rule {rule.identifier} is declared more than once; every entry needs a 'variant'"
            )

    allow_marker = str(raw.get("allow_marker", "")).strip()
    if not allow_marker:
        raise RulesError("rules file must declare a non-empty 'allow_marker'")

    scan_dirs = read_path_list(raw, "scan_dirs", directory=True)
    if not scan_dirs:
        raise RulesError("rules file must declare a non-empty 'scan_dirs'")
    scan_files = read_path_list(raw, "scan_files", directory=False)

    max_file_bytes = raw.get("max_file_bytes", 4 * 1024 * 1024)
    if isinstance(max_file_bytes, bool) or not isinstance(max_file_bytes, int) or max_file_bytes < 1:
        raise RulesError(f"'max_file_bytes' must be a positive integer, got {max_file_bytes!r}")

    exclude_dir_names = read_exclude_dir_names(raw, "exclude_dir_names")
    exclude_output_dir_names = read_exclude_dir_names(raw, "exclude_output_dir_names")
    both = sorted(exclude_dir_names & exclude_output_dir_names)
    if both:
        # Skipped everywhere or only beside a project file: a name cannot be both.
        raise RulesError(f"{both[0]!r} is in both exclude_dir_names and exclude_output_dir_names")

    pinned_markers, comment_pins = read_pinned_markers(raw, {rule.identifier for rule in rules})
    exclude_paths = read_exclude_paths(raw, scan_dirs, scan_files)
    qml_text_rule, qml_text_prefix, qml_markup_exempt = read_qml_plain_text(
        raw, scan_dirs, exclude_paths, {rule.identifier for rule in rules})
    arg_chain_rule, arg_chain_prefix, arg_chain_excluded = read_qml_arg_chain(
        raw, scan_dirs, exclude_paths,
        {rule.identifier for rule in rules} | ({qml_text_rule.identifier} if qml_text_rule else set()))
    return Config(
        allow_marker=allow_marker,
        marker=marker_regex(allow_marker),
        scan_dirs=scan_dirs,
        scan_files=scan_files,
        exclude_dir_names=exclude_dir_names,
        exclude_output_dir_names=exclude_output_dir_names,
        exclude_paths=exclude_paths,
        include_extensions=include_extensions,
        max_file_bytes=max_file_bytes,
        rules=tuple(rules),
        non_code_extensions=non_code_extensions,
        non_code_names=non_code_names,
        pinned_markers=pinned_markers,
        comment_pins=comment_pins,
        qml_text_rule=qml_text_rule,
        qml_text_prefix=qml_text_prefix,
        qml_markup_exempt=qml_markup_exempt,
        arg_chain_rule=arg_chain_rule,
        arg_chain_prefix=arg_chain_prefix,
        arg_chain_excluded=arg_chain_excluded,
    )


def read_qml_plain_text(raw: dict, scan_dirs: tuple[str, ...], exclude_paths: tuple[str, ...],
                        declared: set[str]) -> tuple[Rule | None, str, tuple[tuple[str, str], ...]]:
    """``qml_plain_text``: absent, or exactly {"id", "category", "message", "path_prefix"} and
    optionally "markup_exempt_prefixes" (``read_markup_exemptions``).

    The prefix is a directory inside a scan root and outside every exclusion, so the check reads
    files the scan reads; its id may not repeat a line rule's id, so a report names one check.
    """
    if "qml_plain_text" not in raw:
        return None, "", ()
    entry = raw["qml_plain_text"]
    keys = {"id", "category", "message", "path_prefix"}
    if not isinstance(entry, dict) or not keys <= set(entry) <= keys | {"markup_exempt_prefixes"} \
            or not all(isinstance(entry[key], str) and entry[key].strip() for key in keys):
        raise RulesError("'qml_plain_text' must have exactly 'id', 'category', 'message' and "
                         "'path_prefix', each a non-empty string, and optionally 'markup_exempt_prefixes'")
    identifier = entry["id"].strip()
    if identifier in declared:
        raise RulesError(f"qml_plain_text id {identifier!r} is already a rule id")
    prefix = check_relative_path("qml_plain_text path_prefix", entry["path_prefix"], directory=True)
    if not any(prefix.startswith(scan_dir + "/") for scan_dir in scan_dirs):
        raise RulesError(f"qml_plain_text path_prefix {prefix!r} is not inside any scan_dirs entry")
    if any(prefix.startswith(excluded) for excluded in exclude_paths):
        raise RulesError(f"qml_plain_text path_prefix {prefix!r} lies in an excluded path")
    rule = Rule(identifier=identifier, category=entry["category"], message=entry["message"],
                regex=re.compile(r"(?!)"))
    return rule, prefix, read_markup_exemptions(entry.get("markup_exempt_prefixes", []), prefix)


def read_markup_exemptions(values: object, prefix: str) -> tuple[tuple[str, str], ...]:
    """``markup_exempt_prefixes``: [{"path_prefix", "reason"}], each a directory strictly inside
    the check's ``prefix`` where a rich format needs no ``// markup:`` reason, because its files
    are a vendored copy that cannot carry this project's comments. An unformatted binding is still
    reported there. Anything else makes the rules file unusable."""
    if not isinstance(values, list):
        raise RulesError("qml_plain_text 'markup_exempt_prefixes' must be an array")
    exemptions = []
    for value in values:
        if not isinstance(value, dict) or set(value) != {"path_prefix", "reason"} \
                or not isinstance(value["reason"], str) or not re.search(r"\w", value["reason"]):
            raise RulesError(f"markup_exempt_prefixes entry {value!r} must have exactly 'path_prefix' "
                             "and a non-empty 'reason'")
        exempt = check_relative_path("markup_exempt_prefixes path_prefix", value["path_prefix"], directory=True)
        if exempt == prefix or not exempt.startswith(prefix):
            raise RulesError(f"markup_exempt_prefixes entry {exempt!r} is not a directory inside {prefix!r}")
        exemptions.append((exempt, value["reason"].strip()))
    return tuple(exemptions)


def read_qml_arg_chain(raw: dict, scan_dirs: tuple[str, ...], exclude_paths: tuple[str, ...],
                       declared: set[str]) -> tuple[Rule | None, str, tuple[tuple[str, str], ...]]:
    """``qml_arg_chain`` (TXT-002): absent, or exactly {"id", "category", "message",
    "path_prefix"} and optionally "exclude_prefixes": [{"path_prefix", "reason"}], each a directory
    strictly inside the prefix that the check does not read (a vendored copy that must still run
    on a Qt without the multi-argument arg()). The prefix follows the rules of qml_plain_text's;
    the id repeats no other check's id."""
    if "qml_arg_chain" not in raw:
        return None, "", ()
    entry = raw["qml_arg_chain"]
    keys = {"id", "category", "message", "path_prefix"}
    if not isinstance(entry, dict) or not keys <= set(entry) <= keys | {"exclude_prefixes"} \
            or not all(isinstance(entry[key], str) and entry[key].strip() for key in keys):
        raise RulesError("'qml_arg_chain' must have exactly 'id', 'category', 'message' and "
                         "'path_prefix', each a non-empty string, and optionally 'exclude_prefixes'")
    identifier = entry["id"].strip()
    if identifier in declared:
        raise RulesError(f"qml_arg_chain id {identifier!r} is already a rule id")
    prefix = check_relative_path("qml_arg_chain path_prefix", entry["path_prefix"], directory=True)
    if not any(prefix.startswith(scan_dir + "/") for scan_dir in scan_dirs):
        raise RulesError(f"qml_arg_chain path_prefix {prefix!r} is not inside any scan_dirs entry")
    if any(prefix.startswith(excluded) for excluded in exclude_paths):
        raise RulesError(f"qml_arg_chain path_prefix {prefix!r} lies in an excluded path")
    values = entry.get("exclude_prefixes", [])
    if not isinstance(values, list):
        raise RulesError("qml_arg_chain 'exclude_prefixes' must be an array")
    excluded = []
    for value in values:
        if not isinstance(value, dict) or set(value) != {"path_prefix", "reason"} \
                or not isinstance(value["reason"], str) or not re.search(r"\w", value["reason"]):
            raise RulesError(f"qml_arg_chain exclude_prefixes entry {value!r} must have exactly "
                             "'path_prefix' and a non-empty 'reason'")
        inner = check_relative_path("qml_arg_chain exclude_prefixes path_prefix", value["path_prefix"],
                                    directory=True)
        if inner == prefix or not inner.startswith(prefix):
            raise RulesError(f"qml_arg_chain exclude_prefixes entry {inner!r} is not a directory inside {prefix!r}")
        excluded.append((inner, value["reason"].strip()))
    rule = Rule(identifier=identifier, category=entry["category"], message=entry["message"],
                regex=re.compile(r"(?!)"))
    return rule, prefix, tuple(excluded)


def read_include_extensions(raw: dict) -> frozenset[str]:
    """``include_extensions``, each a lower-case suffix with its leading dot.

    Matched against path.suffix.lower(), so an entry without its dot or in upper case would
    never match anything and silently drop its files from the scan: refuse it instead.
    """
    raw_extensions = raw.get("include_extensions", [])
    if not isinstance(raw_extensions, list) or not raw_extensions:
        raise RulesError("rules file must declare a non-empty 'include_extensions'")
    for extension in raw_extensions:
        if not isinstance(extension, str) or not _EXTENSION.match(extension):
            raise RulesError(
                f"include_extensions entry {extension!r} must be a lower-case suffix with "
                "its leading dot, such as '.cs'"
            )
    return frozenset(raw_extensions)


def read_non_code(raw: dict, scanned: frozenset[str]) -> tuple[frozenset[str], frozenset[str]]:
    """``non_code_extensions`` and ``non_code_names``: the files under a scan root that are known
    not to be code and are not read.

    A suffix is written like an include_extensions entry and may not also be one. A name is one
    file name without a suffix, so it can never stand for a file of a scanned type.
    """
    extensions = raw.get("non_code_extensions", [])
    names = raw.get("non_code_names", [])
    if not isinstance(extensions, list) or not isinstance(names, list):
        raise RulesError("'non_code_extensions' and 'non_code_names' must be arrays of strings")
    for extension in extensions:
        if not isinstance(extension, str) or not _EXTENSION.match(extension):
            raise RulesError(
                f"non_code_extensions entry {extension!r} must be a lower-case suffix with its "
                "leading dot, such as '.png'"
            )
        if extension in scanned:
            raise RulesError(f"non_code_extensions entry {extension!r} is also in include_extensions")
    for name in names:
        if not isinstance(name, str) or name in (".", "..") or not _PATH_SEGMENT.match(name) \
                or Path(name).suffix:
            raise RulesError(f"non_code_names entry {name!r} must be one file name without a suffix")
    return frozenset(extensions), frozenset(names)


def read_only_extensions(key: str, entry: dict, scanned: frozenset[str],
                         field: str = "only_extensions") -> frozenset[str]:
    """A rule's ``only_extensions`` (or ``ignore_case_extensions``, named by ``field``): absent, or
    a non-empty list of scanned extensions."""
    if field not in entry:
        return frozenset()
    values = entry[field]
    if not isinstance(values, list) or not values:
        raise RulesError(f"rule {key}: '{field}' must be a non-empty array")
    for extension in values:
        if not isinstance(extension, str) or not _EXTENSION.match(extension):
            raise RulesError(
                f"rule {key}: {field} entry {extension!r} must be a lower-case suffix "
                "with its leading dot"
            )
        if extension not in scanned:
            # The rule would never see such a file: an entry that cannot apply is a mistake.
            raise RulesError(
                f"rule {key}: {field} entry {extension!r} is not in include_extensions"
            )
    return frozenset(values)


def read_path_list(raw: dict, key: str, directory: bool) -> tuple[str, ...]:
    """``scan_dirs`` (written without a trailing '/') or ``scan_files``, as checked paths."""
    values = raw.get(key, [])
    if not isinstance(values, list):
        raise RulesError(f"'{key}' must be an array of strings")
    checked = []
    for value in values:
        written = value + "/" if directory and isinstance(value, str) else value
        checked.append(check_relative_path(f"{key} entry", written, directory))
    return tuple(value[:-1] if directory else value for value in checked)


def read_exclude_dir_names(raw: dict, key: str) -> frozenset[str]:
    """``exclude_dir_names`` or ``exclude_output_dir_names``: plain directory names, each one
    path segment."""
    if "exclude_dirs" in raw:
        # The old single list excluded every name at any depth; refuse it rather than guess
        # which of its entries were meant as names and which as paths.
        raise RulesError("'exclude_dirs' is replaced by 'exclude_dir_names' and 'exclude_paths'")
    values = raw.get(key, [])
    if not isinstance(values, list):
        raise RulesError(f"'{key}' must be an array of strings")
    for value in values:
        if not isinstance(value, str) or value in (".", "..") or not _PATH_SEGMENT.match(value):
            raise RulesError(f"{key} entry {value!r} must be one directory name")
    return frozenset(values)


def read_exclude_paths(raw: dict, scan_dirs: tuple[str, ...],
                       scan_files: tuple[str, ...]) -> tuple[str, ...]:
    """``exclude_paths``: directories inside a scan root, each ending in '/'.

    An entry outside every scan root excludes nothing, and one that equals or encloses a scan
    root (or a scan file) would switch the boundary off for all of it: both are refused.
    """
    values = raw.get("exclude_paths", [])
    if not isinstance(values, list):
        raise RulesError("'exclude_paths' must be an array of strings")
    checked = tuple(check_relative_path("exclude_paths entry", value, True) for value in values)
    for value in checked:
        swallowed = [d for d in scan_dirs if (d + "/").startswith(value)]
        swallowed += [f for f in scan_files if f.startswith(value)]
        if swallowed:
            raise RulesError(f"exclude_paths entry {value!r} would exclude {swallowed[0]!r}, "
                             "which the scan is configured to read")
        if not any(value.startswith(d + "/") for d in scan_dirs):
            raise RulesError(f"exclude_paths entry {value!r} is not inside any scan_dirs entry, "
                             "so it excludes nothing")
    return checked


def read_pinned_markers(raw: dict, declared: set[str]
                        ) -> tuple[tuple[tuple[str, str, str], ...], frozenset[tuple[str, str, str]]]:
    """``allow_markers``: one {"file", "rule", "match"} object per marker the repository carries,
    and the (file, rule, match) of every pin that also says ``"in_comment": true``.

    ``match`` is the exact text of the one hit the marker lifts, as the rule's pattern matches it,
    so the pin says what is allowed and not merely where. ``in_comment`` (optional, a boolean)
    says where on its line: inside a comment (audit 2026-11-03, N2-8).
    """
    values = raw.get("allow_markers", [])
    if not isinstance(values, list):
        raise RulesError("'allow_markers' must be an array of {\"file\", \"rule\", \"match\"} objects")
    pins = []
    in_comment = set()
    for value in values:
        if not isinstance(value, dict) or not {"file", "rule", "match"} <= set(value) <= {
                "file", "rule", "match", "in_comment"}:
            raise RulesError(f"allow_markers entry {value!r} must have exactly 'file', 'rule' and "
                             "'match', and optionally 'in_comment'")
        relative = check_relative_path("allow_markers file", value["file"], directory=False)
        if value["rule"] not in declared:
            raise RulesError(f"allow_markers entry {value!r} names a rule that is not declared")
        match = value["match"]
        if not isinstance(match, str) or not match or "\n" in match or "\r" in match:
            raise RulesError(f"allow_markers entry {value!r}: 'match' must be the text of one hit")
        if not isinstance(value.get("in_comment", False), bool):
            raise RulesError(f"allow_markers entry {value!r}: 'in_comment' must be true or false")
        pins.append((relative, value["rule"], match))
        if value.get("in_comment", False):
            in_comment.add((relative, value["rule"], match))
    return tuple(pins), frozenset(in_comment)


def missing_as_written(root: Path, relative: str, directory: bool) -> str | None:
    """None when ``relative`` exists under ``root``, spelled exactly so, as a directory or a
    regular file; otherwise why not.

    Every segment is looked up in its parent's listing, so a case-only difference counts as
    missing even on a case-insensitive file system. The final check is ``os.stat``, which
    raises on every Python version where ``Path.is_dir()`` / ``is_file()`` would answer False
    for an entry that merely cannot be stat-ed (3.14 swallows every OSError there).
    """
    current = root
    for segment in relative.rstrip("/").split("/"):
        try:
            names = os.listdir(current)
        except OSError as exc:
            return f"cannot list {relative_path(root, current) or '.'}: {exc}"
        if segment not in names:
            return "does not exist as written"
        current = current / segment
    try:
        mode = os.stat(current).st_mode
    except OSError as exc:
        return f"cannot be stat-ed: {exc}"
    if directory and not stat.S_ISDIR(mode):
        return "is not a directory"
    if not directory and not stat.S_ISREG(mode):
        return "is not a regular file"
    return None


def is_directory_link(path: str) -> bool:
    """True for a symbolic link, or a Windows junction, that stands in for a directory."""
    status = os.lstat(path)
    if stat.S_ISLNK(status.st_mode):
        return True
    junction = getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", None)
    return junction is not None and getattr(status, "st_reparse_tag", 0) == junction


def iter_candidate_files(root: Path, config: Config, errors: list[str],
                         roots: list[str] | None = None) -> Iterable[Path]:
    """Yield every file worth reading, from the scan directories and the root files.

    ``scan_files`` exists because the repository root holds files that are part of
    the build - the top-level ``CMakeLists.txt`` and the shared MSBuild files - and
    walking the root itself would drag in every build and artifact directory.

    A candidate that cannot be stat-ed, or is larger than ``max_file_bytes``, a directory
    that cannot be listed, a configured scan root, scan file or exclusion that does not
    exist as written, and a symbolic link or junction to a directory met inside a scan root
    are not scanned: each is appended to ``errors`` instead, which fails the run. Skipping
    them silently would let a forbidden token pass just by living in such a place. Every
    scan root and scan file actually read is appended to ``roots``.
    """
    roots = [] if roots is None else roots

    def unlistable(exc: OSError) -> None:
        errors.append(f"cannot list {relative_path(root, Path(exc.filename or ''))}: {exc}")

    def readable_size(path: Path) -> bool:
        try:
            size = path.stat().st_size
        except OSError as exc:
            errors.append(f"cannot stat {relative_path(root, path)}: {exc}")
            return False
        if size > config.max_file_bytes:
            errors.append(
                f"{relative_path(root, path)} is {size} bytes, over max_file_bytes "
                f"({config.max_file_bytes}); it was not scanned"
            )
            return False
        return True

    project_directories: dict[Path, bool] = {}

    def holds_project(directory: Path) -> bool:
        if directory not in project_directories:
            try:
                project_directories[directory] = any(
                    entry.name.lower().endswith(PROJECT_FILE_SUFFIX) and entry.is_file()
                    for entry in directory.iterdir()
                )
            except OSError as exc:
                unlistable(exc)
                # An unreadable ancestor cannot establish an output exemption.
                project_directories[directory] = True
        return project_directories[directory]

    for excluded in config.exclude_paths:
        problem = missing_as_written(root, excluded, directory=True)
        if problem:
            errors.append(f"exclude_paths entry {excluded} {problem}; remove or correct it")

    for scan_file in config.scan_files:
        problem = missing_as_written(root, scan_file, directory=False)
        if problem:
            errors.append(f"configured scan file {scan_file} {problem}")
            continue
        roots.append(scan_file)
        candidate = root / scan_file
        if readable_size(candidate):
            yield candidate

    for scan_dir in config.scan_dirs:
        problem = missing_as_written(root, scan_dir, directory=True)
        if problem:
            errors.append(f"configured scan root {scan_dir} {problem}")
            continue
        roots.append(scan_dir)
        for dirpath, dirnames, filenames in os.walk(root / scan_dir, onerror=unlistable):
            here = relative_path(root, Path(dirpath))
            # Only an outermost project's outputs are excluded. A child .csproj does not
            # remove its bin/obj from the parent project's recursive Compile glob.
            directory = Path(dirpath)
            project_directories[directory] = any(name.lower().endswith(PROJECT_FILE_SUFFIX) for name in filenames)
            project = project_directories[directory] and not any(
                holds_project(parent) for parent in directory.parents if parent.is_relative_to(root)
            )
            kept = []
            for name in sorted(dirnames):
                if name in config.exclude_dir_names or f"{here}/{name}/" in config.exclude_paths:
                    continue
                if project and name in config.exclude_output_dir_names:
                    continue
                try:
                    linked = is_directory_link(os.path.join(dirpath, name))
                except OSError as exc:
                    errors.append(f"cannot stat {here}/{name}: {exc}")
                    continue
                if linked:
                    # os.walk does not follow a symbolic link (and follows a junction): either
                    # way the boundary would depend on where the link points. Report it.
                    errors.append(
                        f"{here}/{name} is a symbolic link or junction to a directory and was not "
                        "scanned; replace it with a real directory or exclude it by path"
                    )
                    continue
                kept.append(name)
            dirnames[:] = kept
            for filename in sorted(filenames):
                path = Path(dirpath) / filename
                suffix = path.suffix.lower()
                if suffix not in config.include_extensions:
                    # A type the rules do not read must be known not to be code: a .c, .inl or .pyw
                    # beside the sources would otherwise escape every rule without a word.
                    known = suffix in config.non_code_extensions if suffix else filename in config.non_code_names
                    if not known:
                        errors.append(
                            f"{relative_path(root, path)} is of a file type the scan neither reads nor lists as "
                            "non-code; add its suffix to include_extensions if it is code, or to "
                            "non_code_extensions (non_code_names for a file without one) if it is not"
                        )
                    continue
                if readable_size(path):
                    yield path


def relative_path(root: Path, path: Path) -> str:
    """Repository-relative path with forward slashes, as allowances are written."""
    try:
        return path.relative_to(root).as_posix()
    except ValueError:
        # Outside the root: an absolute path never equals a validated allowance.
        return path.as_posix()


@dataclass(frozen=True)
class ScanResult:
    violations: list[Violation]
    markers: list[AllowMarker]
    errors: list[str]
    scanned: int
    roots: list[str]


def line_markers(line: str, config: Config, relative: str, line_number: int,
                 errors: list[str]) -> dict[str, str]:
    """Rule id -> reason for every well-formed, pinned allow marker on ``line``.

    A marker naming a rule id that ``rules.json`` does not declare is an error: it would
    lift nothing, and is most likely a renamed rule or a typo hiding behind a review. A
    marker whose file and rule ``allow_markers`` does not list is an error too, and lifts
    nothing: a new exemption has to be added to the configuration, where review sees it.
    """
    found: dict[str, str] = {}
    if config.allow_marker not in line:
        return found
    declared = {rule.identifier for rule in config.rules}
    pinned = {(file, rule) for file, rule, _ in config.pinned_markers}
    for match in config.marker.finditer(line):
        rule_id, reason = match.group("rule"), match.group("reason")
        if not re.search(r"\w", reason):
            continue
        if rule_id not in declared:
            errors.append(
                f"{relative}:{line_number}: {config.allow_marker}({rule_id}) names a rule "
                "that rules.json does not declare"
            )
            continue
        if (relative, rule_id) not in pinned:
            errors.append(
                f"{relative}:{line_number}: {config.allow_marker}({rule_id}) is not pinned in "
                "rules.json 'allow_markers', so it lifts nothing"
            )
            continue
        found.setdefault(rule_id, reason)
    return found


def scan_file(path: Path, config: Config, relative: str, errors: list[str],
              qml_sources: dict[str, tuple[Path, str]]) -> tuple[list[Violation], list[AllowMarker]]:
    """Match every rule that applies to ``relative`` against every line of ``path``.

    ``relative`` is the file's repository-relative path with forward slashes; a rule's
    ``allow_paths`` and ``allow_path_prefixes`` are compared with it and nothing else.
    A file that cannot be read, or that holds NUL bytes, is reported in ``errors``. A file the
    QML text-format check reads is added to ``qml_sources`` for ``scan_qml_text``, which needs
    every component of the tree before it can check any one file.
    """
    rules = [rule for rule in config.rules if rule.applies_to(relative)]
    try:
        data = path.read_bytes()
    except OSError as exc:
        errors.append(f"cannot read {relative}: {exc}")
        return [], []
    if b"\x00" in data:
        errors.append(
            f"{relative} contains NUL bytes (UTF-16 or binary?); the checker reads UTF-8 "
            "text only, so it could not scan this file"
        )
        return [], []
    text = data.decode("utf-8", errors="replace")

    violations: list[Violation] = []
    markers: list[AllowMarker] = []
    for line_number, line in enumerate(text.splitlines(), start=1):
        allowed = line_markers(line, config, relative, line_number, errors)
        # Every hit of a marked rule id on this line, each with the rule entry that made it.
        marked: dict[str, list[tuple[Rule, re.Match[str]]]] = {rule_id: [] for rule_id in allowed}
        for rule in rules:
            regex = rule.regex_for(relative)
            if rule.identifier in allowed:
                marked[rule.identifier].extend((rule, hit) for hit in regex.finditer(line))
            elif regex.search(line):
                violations.append(
                    Violation(path=path, line_number=line_number, rule=rule, line=line)
                )
        for rule_id, reason in allowed.items():
            found = [(rule, hit.group(0)) for rule, hit in marked[rule_id]]
            if len(found) == 1:
                found += further_hits(line, marked[rule_id][0][1],
                                      [rule for rule in rules if rule.identifier == rule_id], relative)
            in_comment = len(found) == 1 and comment_holds(line, relative, marked[rule_id][0][1].start())
            hit = lifted_hit(config, relative, line_number, rule_id,
                             [matched for _, matched in found], errors, in_comment)
            if hit is not None:
                markers.append(AllowMarker(path, line_number, rule_id, reason, hit))
                continue
            for rule in dict.fromkeys(rule for rule, _ in found):
                violations.append(
                    Violation(path=path, line_number=line_number, rule=rule, line=line)
                )
    if reads_qml_text(config, relative):
        qml_sources[relative] = (path, text)
    if reads_arg_chain(config, relative):
        source_lines = text.split("\n")
        violations.extend(Violation(path=path, line_number=line, rule=config.arg_chain_rule,
                                    line=source_lines[line - 1])
                          for line in qml_text.chained_arg_lines(text))
    return violations, markers


def scan_qml_text(config: Config, qml_sources: dict[str, tuple[Path, str]]) -> tuple[list[Violation], set[str]]:
    """The QML text-format violations of every file in ``qml_sources``, and the markup exemptions
    that lifted at least one report. A component file whose root is a text item renders text the
    way its root does wherever it is used, so the components are read from all of them first
    (qml_text.component_formats)."""
    if config.qml_text_rule is None:
        return [], set()
    kinds = qml_text.component_formats(
        qml_text.component_sources({relative: text for relative, (_, text) in qml_sources.items()}))
    violations: list[Violation] = []
    used: set[str] = set()
    for relative, (path, text) in qml_sources.items():
        exempt = next((prefix for prefix, _ in config.qml_markup_exempt if relative.startswith(prefix)), None)
        found = qml_text.unformatted_text_lines(text, kinds, markup_needs_reason=exempt is None)
        if exempt is not None and qml_text.unformatted_text_lines(text, kinds) != found:
            used.add(exempt)
        # qml_text counts lines by "\n" only, as QML does; splitlines() would also break at a
        # lone "\r" or U+2028 and shift the shown line.
        source_lines = text.split("\n")
        for line_number in found:
            violations.append(Violation(path=path, line_number=line_number, rule=config.qml_text_rule,
                                        line=source_lines[line_number - 1]))
    return violations, used


_ARG_CHAIN_EXTENSIONS = (".qml", ".js", ".mjs")


def reads_arg_chain(config: Config, relative: str) -> bool:
    """True when the chained-arg() check (TXT-002) reads ``relative``: a .qml or .js file under its
    prefix and outside every exclude_prefixes entry."""
    return (config.arg_chain_rule is not None and relative.startswith(config.arg_chain_prefix)
            and relative.lower().endswith(_ARG_CHAIN_EXTENSIONS)
            and not any(relative.startswith(inner) for inner, _ in config.arg_chain_excluded))


def reads_qml_text(config: Config, relative: str) -> bool:
    """True when the QML text-format check reads ``relative``."""
    return (config.qml_text_rule is not None and relative.startswith(config.qml_text_prefix)
            and relative.lower().endswith(".qml"))


def further_hits(line: str, lifted: re.Match[str], rules: Sequence[Rule],
                 relative: str = "") -> list[tuple[Rule, str]]:
    """Hits of ``rules`` that ``line`` still holds once its one hit ``lifted`` is set aside.

    A pattern anchored at the start of the line (NET-009's shell commands) yields one hit per
    line at most, so a second download command appended to a marked line never showed as a
    second hit and the marker lifted the whole line (RV4-5). Every entry of the rule is matched
    again on the line with the lifted hit blanked out; its quote and comment characters stay, so
    the rest of the line is read in the same quoting context. Each further hit is returned with
    the line's own text over its span.
    """
    start, end = lifted.span()
    masked = line[:start] + re.sub(r"[^\"'#]", " ", line[start:end]) + line[end:]
    return [(rule, line[hit.start():hit.end()])
            for rule in rules for hit in rule.regex_for(relative).finditer(masked)]


# Files whose comments open with "//" (and whose '#' is not a comment): C#, C++, QML/JavaScript,
# and Inno Setup Pascal. Everywhere else a comment opens with '#'; "<!--" opens one in any file.
_SLASH_COMMENT_EXTENSIONS = frozenset({".cc", ".cpp", ".cs", ".cxx", ".h", ".hpp", ".iss", ".js",
                                       ".mjs", ".qml"})


def comment_holds(line: str, relative: str, position: int) -> bool:
    """True when ``position`` on ``line`` lies inside a comment: after the first comment opener
    that is not inside a quoted string, or, in a C-family file, inside a ``/* ... */`` block. A
    closed block is skipped whole, so a ``//`` in it (a URL) opens no line comment and the code
    after its ``*/`` stays code (re-review RV5-4)."""
    slash = Path(relative).suffix.lower() in _SLASH_COMMENT_EXTENSIONS
    quote = None
    index = 0
    while index < min(position, len(line)):
        char = line[index]
        if quote is not None:
            if char == "\\":
                index += 2
                continue
            if char == quote:
                quote = None
        elif char in "\"'":
            quote = char
        elif slash and line.startswith("/*", index):
            end = line.find("*/", index + 2)
            if end < 0 or position < end + 2:
                return True
            index = end + 2
            continue
        elif line.startswith("<!--", index) or (line.startswith("//", index) if slash else char == "#"):
            return True
        index += 1
    return False


def lifted_hit(config: Config, relative: str, line_number: int, rule_id: str, hits: list[str],
               errors: list[str], in_comment: bool = False) -> str | None:
    """The one hit a pinned marker lifts on its line, or None with the reason in ``errors``.

    The marker lifts a hit only when it is the rule's one hit on the line and its text is the text
    a pin of this file and rule names: a second hit added to a marked line, or another one in its
    place, is reported rather than lifted along with it. A pin that says ``in_comment`` lifts its
    hit only when ``in_comment`` (the hit lies inside a comment on its line) holds too.
    """
    marker = f"{relative}:{line_number}: {config.allow_marker}({rule_id})"
    if not hits:
        # A marker with nothing to lift is either stale or waiting to hide a future hit.
        errors.append(f"{marker} lifts no hit on its line; remove it and its 'allow_markers' entry")
        return None
    pinned = sorted({match for file, rule, match in config.pinned_markers if (file, rule) == (relative, rule_id)})
    if len(hits) == 1 and hits[0] in pinned:
        if (relative, rule_id, hits[0]) in config.comment_pins and not in_comment:
            errors.append(f"{marker} lifts nothing: rules.json pins {hits[0]!r} in this file to a comment, "
                          "and on this line it is code")
            return None
        return hits[0]
    errors.append(f"{marker} lifts nothing: its line holds the hit(s) {hits!r}, and rules.json pins it "
                  f"to lift exactly one of {pinned!r}")
    return None


def run(root: Path, rules_path: Path) -> ScanResult:
    config = load_config(rules_path)
    violations: list[Violation] = []
    markers: list[AllowMarker] = []
    errors: list[str] = []
    read: list[str] = []
    scanned_files: set[str] = set()
    qml_sources: dict[str, tuple[Path, str]] = {}
    scanned = 0
    for path in iter_candidate_files(root, config, errors, read):
        scanned += 1
        relative = relative_path(root, path)
        scanned_files.add(relative)
        found, honoured = scan_file(path, config, relative, errors, qml_sources)
        violations.extend(found)
        markers.extend(honoured)
    qml_violations, exemptions_used = scan_qml_text(config, qml_sources)
    violations.extend(qml_violations)

    if scanned == 0:
        errors.append(
            "no file was scanned: scan_dirs, scan_files and include_extensions matched "
            "nothing under the root, so a pass would prove nothing"
        )
    errors.extend(stale_allowances(root, config, scanned_files))
    if config.qml_text_rule is not None:
        problem = missing_as_written(root, config.qml_text_prefix, directory=True)
        if problem:
            errors.append(f"qml_plain_text path_prefix {config.qml_text_prefix} {problem}")
        elif not any(reads_qml_text(config, relative) for relative in scanned_files):
            errors.append(f"qml_plain_text read no .qml file under {config.qml_text_prefix}, "
                          "so a pass would prove nothing")
        # A markup exemption that lifts nothing would exempt the next rich text written there: the
        # vendored files now carry their own reasons, or the directory moved.
        for exempt, _ in config.qml_markup_exempt:
            problem = missing_as_written(root, exempt, directory=True)
            if problem is None and exempt not in exemptions_used:
                problem = "lifts no rich-text report"
            if problem:
                errors.append(f"qml_plain_text markup_exempt_prefixes entry {exempt} {problem}; remove or correct it")
    if config.arg_chain_rule is not None:
        problem = missing_as_written(root, config.arg_chain_prefix, directory=True)
        if problem:
            errors.append(f"qml_arg_chain path_prefix {config.arg_chain_prefix} {problem}")
        elif not any(reads_arg_chain(config, relative) for relative in scanned_files):
            errors.append(f"qml_arg_chain read no .qml or .js file under {config.arg_chain_prefix}, "
                          "so a pass would prove nothing")
        # An exclusion whose directory is gone would leave out whatever is created there next.
        for inner, _ in config.arg_chain_excluded:
            problem = missing_as_written(root, inner, directory=True)
            if problem:
                errors.append(f"qml_arg_chain exclude_prefixes entry {inner} {problem}; remove or correct it")

    # Every pinned marker must be present, as often as it is pinned: a pin left behind by a
    # removed marker would quietly admit the next marker written in that file for that rule.
    expected = Counter(config.pinned_markers)
    present = Counter((relative_path(root, marker.path), marker.rule_id, marker.match) for marker in markers)
    for (relative, rule_id, match), count in sorted(expected.items()):
        if present[(relative, rule_id, match)] != count:
            errors.append(
                f"rules.json pins {count} {config.allow_marker}({rule_id}) marker(s) lifting {match!r} "
                f"in {relative}, the scan found {present[(relative, rule_id, match)]}"
            )
    roots = [d for d in config.scan_dirs if d in read] + [f for f in config.scan_files if f in read]
    return ScanResult(violations, markers, errors, scanned, roots)


def stale_allowances(root: Path, config: Config, scanned_files: set[str]) -> list[str]:
    """One error per allowance that no longer names what it was written for: an ``allow_paths``
    entry that is not a file this run scanned, an ``allow_path_prefixes`` entry that is not a
    directory. Such an entry exempts nothing today and whatever file lands at that path next."""
    errors = []
    for rule in config.rules:
        for allowed in sorted(rule.allow_paths):
            if allowed in scanned_files:
                continue
            problem = missing_as_written(root, allowed, directory=False) or "is not a file the scan reads"
            errors.append(f"rule {rule.key}: allow_paths entry {allowed} {problem}; remove or correct it")
        for prefix in rule.allow_path_prefixes:
            problem = missing_as_written(root, prefix, directory=True)
            if problem:
                errors.append(f"rule {rule.key}: allow_path_prefixes entry {prefix} {problem}; "
                              "remove or correct it")
    return errors


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Static hard-boundary checker for MentorRecorder."
    )
    parser.add_argument(
        "--root",
        default=str(Path(__file__).resolve().parents[2]),
        help="repository root (default: two levels above this script)",
    )
    parser.add_argument(
        "--rules",
        default=str(Path(__file__).resolve().parent / RULES_FILENAME),
        help=f"path to {RULES_FILENAME}",
    )
    parser.add_argument(
        "--json", action="store_true", help="emit machine-readable JSON output"
    )
    args = parser.parse_args(argv)

    # Force UTF-8 so a legacy Windows console code page does not mangle the
    # bilingual messages. Failure to reconfigure the stream is not fatal.
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")  # type: ignore[union-attr]
        except (AttributeError, OSError, ValueError):
            pass

    root = Path(args.root).resolve()
    if not root.is_dir():
        print(f"error: root directory not found: {root}", file=sys.stderr)
        return EXIT_ERROR

    try:
        result = run(root, Path(args.rules).resolve())
    except RulesError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return EXIT_ERROR
    violations, scanned = result.violations, result.scanned

    if args.json:
        print(
            json.dumps(
                {
                    "root": root.as_posix(),
                    "scanned_roots": result.roots,
                    "files_scanned": scanned,
                    "violation_count": len(violations),
                    "violations": [v.to_dict(root) for v in violations],
                    "allow_marker_count": len(result.markers),
                    "allow_markers": [m.to_dict(root) for m in result.markers],
                    "error_count": len(result.errors),
                    "errors": result.errors,
                },
                ensure_ascii=False,
                indent=2,
            )
        )
    else:
        for violation in violations:
            print(violation.format_text(root))
        # Listed on every run, so a new exemption is visible in review rather than silent.
        print(f"\n{len(result.markers)} allow marker(s) honoured:")
        for marker in result.markers:
            print(marker.format_text(root))
        for error in result.errors:
            print(f"error: {error}", file=sys.stderr)
        if result.errors:
            print(
                f"\nERROR: the scan is incomplete ({len(result.errors)} problem(s) above); "
                f"{len(violations)} violation(s) in {scanned} scanned file(s)."
            )
        elif violations:
            print(
                f"\nFAIL: {len(violations)} boundary violation(s) in "
                f"{scanned} scanned file(s)."
            )
        else:
            print(f"OK: no boundary violation. {scanned} file(s) scanned under "
                  f"{', '.join(result.roots) or '<nothing>'}.")

    if result.errors:
        return EXIT_ERROR
    return EXIT_VIOLATION if violations else EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
