#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Find QML Text and Label items that show a bound string without saying how to render it.

A ``Text`` (and a Controls ``Label``, which is one) renders its ``text`` with ``textFormat:
Text.AutoText`` unless told otherwise: a string that looks like markup is shown as styled text,
so ``<img src=...>`` or ``<a href=...>`` in a name, a note, a downloaded entry or anything a player
typed is drawn as an image or a link. Imported, remote and typed text must never be rendered as
rich text, so every ``Text`` or ``Label`` whose ``text`` is bound to anything but a constant must
also say ``textFormat:`` (``Text.PlainText`` for such data, or a deliberate rich format).

What is read
------------
*   Only ``.qml`` files. Comments are dropped and string contents are blanked before anything is
    parsed, so a brace or a ``text:`` inside a string or a comment is not code.
*   An element is a type name (``Text``, ``Label``, ``T.Label``, ...) directly followed by ``{``
    at the start of a statement: at the start of a line, after ``{``, ``}``, ``;``, ``,`` or
    ``[``, or as the value of a binding (``contentItem: Label {``). A name is a type when its last
    segment starts with a capital letter, so ``Behavior on opacity {`` and a JavaScript block are
    not elements.
*   The text types are ``ELEMENT_TYPES`` and every component whose root element is one of them -
    directly or through another such component - and sets no ``textFormat`` itself: a component
    file of the scanned tree (``text_component_types``, by file name, so ``FieldLabel`` for
    ``FieldLabel.qml``) or an inline ``component Name: Text { ... }`` of the same file, which
    shadows a file of that name.
*   ``text:`` and ``textFormat:`` count only as statements of that element itself (not of a
    child element, a ``states`` entry or a script block inside it). ``textFormat: Text.AutoText``
    is the default spelt out and counts as not set.
*   The text of a text-type element is also set, and checked the same way, by
    ``property alias <name>: <id>.text`` (reported on the alias line, since every user of the
    alias sets it), by ``PropertyChanges { target: <id>; text: ... }`` and
    ``PropertyChanges { <id>.text: ... }``, by ``Binding { target: <id>; property: "text";
    value: ... }`` and ``Binding { <id>.text: ... }``, and by ``Binding on text { value: ... }``
    inside the element. ``<id>`` is an ``id:`` of the same file. An assignment in a script block
    (``label.text = name``) is not read.
*   A value whose whole text - followed across line breaks inside brackets, where an operator
    ends a line or starts the next, and onto the next line when nothing follows the colon - is
    string literals and ``qsTr`` / ``qsTranslate`` of string literals joined by ``+`` and nothing
    else, is a constant and needs no ``textFormat``.
    Anything else - ``qsTr("%1").arg(name)``, a property, a model role, a ternary, a script
    block, a template string - is a binding.
*   A deliberate exception is written on the line of the ``text:`` (or ``value:``, or alias)
    itself as a comment ``// markup: <reason>``; the reason may not be empty.

``unformatted_text_lines`` returns the 1-based line of every such binding.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Iterable, Mapping

# The element types whose default text format is AutoText (Label inherits Text). TextEdit and
# TextArea default to PlainText in Qt 6 and are not listed.
ELEMENT_TYPES = frozenset({"Text", "Label"})

# The exception comment, written on the text: line: "// markup: <reason>".
_MARKER = re.compile(r"^//\s*markup:\s*\S")
# A statement of an element that sets one of the two properties. "textFormat" is tried first so
# "text" never matches its prefix; \b keeps textColor:, text.length and the like out.
_PROPERTY = re.compile(r"(textFormat|text)\b[ \t]*:(?!:)")
# The rest of a textFormat value that only spells out the default.
_AUTO_TEXT = re.compile(r"^(?:[A-Za-z_]\w*\.)*AutoText$")
_ID = re.compile(r"id[ \t]*:[ \t]*([A-Za-z_]\w*)\b(?![ \t]*[.(\[])")
_ALIAS = re.compile(r"(?:(?:readonly|default|required)\s+)*property\s+alias\s+\w+\s*:\s*"
                    r"([A-Za-z_]\w*)\.text\b(?![\w.(\[])")
# Statements of a PropertyChanges or Binding element.
_TARGET = re.compile(r"target[ \t]*:[ \t]*([A-Za-z_]\w*)\b(?![ \t]*[.(\[])")
_NAMED_PROPERTY = re.compile(r"property[ \t]*:(?!:)")
_VALUE = re.compile(r"value[ \t]*:(?!:)")
_DOTTED_TEXT = re.compile(r"([A-Za-z_]\w*)\.text[ \t]*:(?!:)")
_SETTERS = frozenset({"PropertyChanges", "Binding"})
_BINDING_ON_TEXT = re.compile(r"(?:^|[\s;{}\[,])Binding\s+on\s+text\s*$")
_INLINE_COMPONENT = r"(?:^|[\s;{}])component\s+([A-Z]\w*)\s*:\s*"
# A string literal after blanking (its quotes around blanked contents), or several joined by "+".
_LITERAL = r"(?:\"_*\"|'_*')"
_STRING = rf"{_LITERAL}(?:\s*\+\s*{_LITERAL})*"
# One constant piece: a literal, or qsTr / qsTranslate of literals; a constant joins pieces by
# "+". A bare piece is one literal, so a run of joined literals can be read only one way and a
# long one that fails to match does not backtrack exponentially.
_TERM = (rf"(?:{_LITERAL}"
         rf"|qsTr\(\s*{_STRING}\s*(?:,\s*{_STRING}\s*)?\)"
         rf"|qsTranslate\(\s*{_STRING}\s*,\s*{_STRING}\s*\))")
_CONSTANT = re.compile(rf"^{_TERM}(?:\s*\+\s*{_TERM})*$")
# A value whose next line starts with one of these characters is continued on that line.
_CONTINUATION_START = "+-*/%?:.&|,"
_CONTINUATION_END = "+-*/%?:.&|,(=!<>"
_IDENTIFIER_CHAR = re.compile(r"[A-Za-z0-9_.]")
_STATEMENT_BEFORE_TYPE = "{};:,["


def mask(text: str) -> tuple[str, dict[int, list[str]]]:
    """``text`` with comments replaced by spaces and string contents by ``_`` (quotes kept,
    newlines kept, so offsets and line numbers are unchanged), and the comments of each 0-based
    line."""
    out: list[str] = []
    comments: dict[int, list[str]] = {}
    line = 0
    index = 0
    size = len(text)
    while index < size:
        char = text[index]
        if char == "\n":
            out.append(char)
            line += 1
            index += 1
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = size if end < 0 else end
            comments.setdefault(line, []).append(text[index:end])
            out.append(" " * (end - index))
            index = end
        elif text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = size if end < 0 else end + 2
            chunk = text[index:end]
            out.append(re.sub(r"[^\n]", " ", chunk))
            line += chunk.count("\n")
            index = end
        elif char in "\"'`":
            close = index + 1
            while close < size and text[close] != char:
                if text[close] == "\\":
                    close += 2
                    continue
                if text[close] == "\n" and char != "`":
                    break
                close += 1
            close = min(close, size)
            body = text[index + 1:close]
            out.append(char + re.sub(r"[^\n]", "_", body))
            line += body.count("\n")
            if close < size and text[close] == char:
                out.append(char)
                close += 1
            index = close
        else:
            out.append(char)
            index += 1
    return "".join(out), comments


def element_before(masked: str, brace: int) -> str | None:
    """The type name directly before the ``{`` at ``brace`` when that brace opens an element,
    otherwise None."""
    end = brace
    while end > 0 and masked[end - 1] in " \t\r\n":
        end -= 1
    start = end
    while start > 0 and _IDENTIFIER_CHAR.match(masked[start - 1]):
        start -= 1
    name = masked[start:end]
    if not name or not re.fullmatch(r"[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*", name):
        return None
    if not name.rsplit(".", 1)[-1][:1].isupper():
        return None
    before = start
    crossed_line = before == 0
    while before > 0 and masked[before - 1] in " \t\r\n":
        crossed_line = crossed_line or masked[before - 1] == "\n"
        before -= 1
    if before == 0 or crossed_line or masked[before - 1] in _STATEMENT_BEFORE_TYPE:
        return name
    return None


def value_end(masked: str, start: int) -> int:
    """Where the binding value that begins at ``start`` ends: at a ``;`` or an unopened closing
    bracket, or at a line break outside brackets unless the expression goes on across it (nothing
    follows the colon yet, or an operator ends the line or starts the next one)."""
    depth = 0
    index = start
    line_start = start
    size = len(masked)
    while index < size:
        char = masked[index]
        if char in "([{":
            depth += 1
        elif char in ")]}":
            if depth == 0:
                return index
            depth -= 1
        elif depth == 0 and char == ";":
            return index
        elif depth == 0 and char == "\n":
            before = masked[line_start:index].rstrip()
            following = masked[index + 1:].lstrip()
            continued = (masked[start:index].strip() == "" or (before != "" and before[-1] in _CONTINUATION_END)
                         or (following != "" and following[0] in _CONTINUATION_START))
            if not continued:
                return index
            line_start = index + 1
        index += 1
    return size


@dataclass
class _Frame:
    element: str | None
    parent: "_Frame | None" = None
    identifier: str | None = None
    # The lines of its own text: bindings that are not constants and carry no markup marker.
    text_lines: list[int] = field(default_factory=list)
    formatted: bool = False
    # The inline component ("component Name: Text {") this element is the root of.
    component: str | None = None
    # PropertyChanges / Binding: the target id, the Binding's property name, the lines of its
    # bound value: statements, and its "<id>.text: <binding>" statements.
    target: str | None = None
    bound_property: str | None = None
    value_lines: list[int] = field(default_factory=list)
    dotted: list[tuple[int, str]] = field(default_factory=list)
    # (line, id) of every "property alias <name>: <id>.text" among its statements.
    aliases: list[tuple[int, str]] = field(default_factory=list)
    # "Binding on text { value: ... }": sets the text of the enclosing element.
    on_text: bool = False


@dataclass
class _QmlFile:
    frames: list[_Frame]
    root: _Frame | None


def _marked(comments: list[str]) -> bool:
    return any(_MARKER.match(comment) for comment in comments)


def _last(element: str | None) -> str:
    return (element or "").rsplit(".", 1)[-1]


def _open(masked: str, brace: int, stack: list[_Frame]) -> _Frame:
    parent = stack[-1] if stack else None
    element = element_before(masked, brace)
    head = masked[max(0, brace - 200):brace]
    frame = _Frame(element, parent)
    if element is None:
        frame.on_text = bool(_BINDING_ON_TEXT.search(head))
    else:
        inline = re.search(_INLINE_COMPONENT + re.escape(element) + r"\s*$", head)
        frame.component = inline.group(1) if inline else None
    return frame


def _statement(frame: _Frame, text: str, masked: str, index: int, line: int, bound: bool) -> int:
    """Reads the statement of ``frame`` that starts at ``index``; returns where scanning goes on,
    or -1 when it is none of the statements this parser reads. ``bound`` says whether the line
    carries no markup marker."""

    def binding(start: int) -> bool:
        return bound and not _CONSTANT.match(masked[start:value_end(masked, start)].strip())

    hit = _PROPERTY.match(masked, index)
    if hit and frame.element is not None:
        if hit.group(1) == "textFormat":
            value = masked[hit.end():value_end(masked, hit.end())].strip()
            frame.formatted = frame.formatted or not _AUTO_TEXT.match(value)
        elif binding(hit.end()):
            frame.text_lines.append(line + 1)
        return hit.end()
    if frame.element is not None:
        hit = _ID.match(masked, index)
        if hit:
            frame.identifier = hit.group(1)
            return hit.end()
        hit = _ALIAS.match(masked, index)
        if hit:
            if bound:
                frame.aliases.append((line + 1, hit.group(1)))
            return hit.end()
    if _last(frame.element) in _SETTERS or frame.on_text:
        hit = _VALUE.match(masked, index)
        if hit:
            if binding(hit.end()):
                frame.value_lines.append(line + 1)
            return hit.end()
    if _last(frame.element) in _SETTERS:
        hit = _TARGET.match(masked, index)
        if hit:
            frame.target = hit.group(1)
            return hit.end()
        hit = _NAMED_PROPERTY.match(masked, index)
        if hit:
            frame.bound_property = text[hit.end():value_end(masked, hit.end())].strip().strip("\"'")
            return hit.end()
        hit = _DOTTED_TEXT.match(masked, index)
        if hit:
            if binding(hit.end()):
                frame.dotted.append((line + 1, hit.group(1)))
            return hit.end()
    return -1


def _parse(text: str) -> _QmlFile:
    masked, comments = mask(text)
    stack: list[_Frame] = []
    frames: list[_Frame] = []
    root: _Frame | None = None
    statement_start = True
    line = 0
    index = 0
    size = len(masked)
    while index < size:
        char = masked[index]
        if char == "\n":
            line += 1
            statement_start = True
            index += 1
            continue
        if char in " \t\r":
            index += 1
            continue
        if char == ";":
            statement_start = True
            index += 1
            continue
        if statement_start and stack and (stack[-1].element is not None or stack[-1].on_text):
            resume = _statement(stack[-1], text, masked, index, line, not _marked(comments.get(line, [])))
            if resume >= 0:
                statement_start = False
                index = resume
                continue
        statement_start = False
        if char == "{":
            frame = _open(masked, index, stack)
            if root is None and frame.element is not None and not stack:
                root = frame
            stack.append(frame)
            statement_start = True
        elif char == "}":
            if stack:
                frames.append(stack.pop())
            statement_start = True
        index += 1
    frames.extend(reversed(stack))
    return _QmlFile(frames, root)


def _is_text(element: str | None, types: Iterable[str]) -> bool:
    name = _last(element)
    return name in ELEMENT_TYPES or name in types


def text_component_types(sources: Iterable[tuple[str, str]]) -> frozenset[str]:
    """The names, among ``sources`` (component name, file text), of every component whose root
    element is a text type - ``Text``, ``Label`` or another such component - and sets no
    ``textFormat`` (or only ``Text.AutoText``): a ``text`` given where it is used is rendered as
    AutoText. Two files of one name both count."""
    roots = [(name, _parse(source).root) for name, source in sources]
    types: set[str] = set()
    changed = True
    while changed:
        changed = False
        for name, root in roots:
            if name not in types and root is not None and not root.formatted and _is_text(root.element, types):
                types.add(name)
                changed = True
    return frozenset(types)


def unformatted_text_lines(text: str, text_types: Iterable[str] = ()) -> list[int]:
    """1-based lines of every ``text`` binding of a text-type element that sets no ``textFormat``,
    except constants and lines carrying the ``// markup: <reason>`` comment. ``text_types`` names
    the component files whose root is an unformatted text element (``text_component_types``)."""
    parsed = _parse(text)
    inline = {frame.component: frame for frame in parsed.frames if frame.component}
    types = set(text_types) - set(inline)
    changed = True
    while changed:
        changed = False
        for name, frame in inline.items():
            if name not in types and not frame.formatted and _is_text(frame.element, types):
                types.add(name)
                changed = True
    by_id = {frame.identifier: frame for frame in parsed.frames if frame.identifier}

    def unformatted(frame: _Frame | None) -> bool:
        return frame is not None and frame.element is not None and _is_text(frame.element, types) \
            and not frame.formatted

    found: list[int] = []
    for frame in parsed.frames:
        if unformatted(frame):
            found.extend(frame.text_lines)
        setter = _last(frame.element)
        if setter == "PropertyChanges" and unformatted(by_id.get(frame.target or "")):
            found.extend(frame.text_lines)
        if setter == "Binding" and frame.bound_property == "text" and unformatted(by_id.get(frame.target or "")):
            found.extend(frame.value_lines)
        if frame.on_text and unformatted(frame.parent):
            found.extend(frame.value_lines)
        found.extend(line for line, target in frame.dotted + frame.aliases if unformatted(by_id.get(target)))
    return sorted(found)


def component_sources(files: Mapping[str, str]) -> list[tuple[str, str]]:
    """``(component name, text)`` for each ``{relative path: text}`` of a ``.qml`` file."""
    return [(path.replace("\\", "/").rsplit("/", 1)[-1][:-len(".qml")], text)
            for path, text in files.items() if path.lower().endswith(".qml")]
