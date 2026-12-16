#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Find QML text items that show a bound string without saying how to render it, or that render
it as markup without saying why.

A ``Text`` (and a Controls ``Label``, which is one) renders its ``text`` with ``textFormat:
Text.AutoText`` unless told otherwise: a string that looks like markup is shown as styled text,
so ``<img src=...>`` or ``<a href=...>`` in a name, a note, a downloaded entry or anything a player
typed is drawn as an image or a link. Imported, remote and typed text must never be rendered as
rich text, so every ``Text`` or ``Label`` whose ``text`` is bound to anything but a constant must
also say ``textFormat: Text.PlainText``. Rendering markup on purpose is allowed only where the
``text:`` line says why, with ``// markup: <reason>`` (audit 2026-12-06, N2-1): the reason is
where a reviewer checks that every piece of outside text in it is escaped.

What is read
------------
*   Only ``.qml`` files. Comments are dropped and string contents are blanked before anything is
    parsed, so a brace or a ``text:`` inside a string or a comment is not code.
*   An element is a type name (``Text``, ``Label``, ``T.Label``, ...) directly followed by ``{``
    at the start of a statement: at the start of a line, after ``{``, ``}``, ``;``, ``,`` or
    ``[``, or as the value of a binding (``contentItem: Label {``). A name is a type when its last
    segment starts with a capital letter, so ``Behavior on opacity {`` and a JavaScript block are
    not elements.
*   The text types are ``BASE_KINDS`` - ``Text`` and ``Label``, which render AutoText unless told
    otherwise, and ``TextEdit`` and ``TextArea``, which render plain text unless told otherwise -
    and every component whose root element is one of them, directly or through another such
    component: a component file of the scanned tree (``component_formats``, by file name, so
    ``FieldLabel`` for ``FieldLabel.qml``) or an inline ``component Name: Text { ... }`` of the
    same file, which shadows a file of that name. A component renders what its root renders.
*   The controls are ``CONTROL_KINDS`` - ``CheckBox``, ``RadioButton``, ``Switch``, ``ToolTip``
    and the buttons, delegates and menu items that show it with an IconLabel (``Button``,
    ``ItemDelegate``, ``MenuItem`` and the like) (``text``), ``Dialog`` (``title``) and
    ``GroupBox`` (``title``) - and every component rooted in one, found the same way. They have
    no ``textFormat``; their style shows the string with a Text in AutoText (``contentItem``,
    ``header``, ``label``). A control, or a component it uses,
    that writes that item itself shows the string with the replacement, which is checked as a
    Text; otherwise the control is AutoText. Only its own ``text:`` / ``title:`` statement is read
    (not an alias, ``PropertyChanges`` or ``Binding`` of it), and the attached ``ToolTip.text`` is
    not read (audit 2026-12-06, RV-T6).
*   A written ``textFormat:`` value is plain when it is exactly ``<Type>.PlainText``, AutoText
    when it is exactly ``<Type>.AutoText``, and rich otherwise: ``RichText``, ``StyledText``,
    ``MarkdownText``, and any expression that can yield one (a ternary, a property, a number).
    Of several, the richest counts.
*   ``text:`` and ``textFormat:`` count only as statements of that element itself (not of a
    child element, a ``states`` entry or a script block inside it).
*   The text of a text-type element is also set, and checked the same way, by
    ``property alias <name>: <id>.text`` (reported on the alias line, since every user of the
    alias sets it), by ``PropertyChanges { target: <id>; text: ... }`` and
    ``PropertyChanges { <id>.text: ... }``, by ``Binding { target: <id>; property: "text";
    value: ... }`` and ``Binding { <id>.text: ... }``, and by ``Binding on text { value: ... }``
    inside the element. ``<id>`` is an ``id:`` of the same file. An assignment in a script block
    (``label.text = name``) is not read.
*   A ``textFormat`` set the same ways (``PropertyChanges``, ``Binding``, ``Binding on
    textFormat``) is reported on its own line unless it is plain or carries the marker.
*   A value whose whole text - followed across line breaks inside brackets, where an operator
    ends a line or starts the next, and onto the next line when nothing follows the colon - is
    string literals and ``qsTr`` / ``qsTranslate`` of string literals joined by ``+`` and nothing
    else, is a constant.
    Anything else - ``qsTr("%1").arg(name)``, a property, a model role, a ternary, a script
    block, a template string - is a binding.

What is reported
----------------
*   AutoText (no ``textFormat``, or ``AutoText`` written): every ``text`` binding that is not a
    constant. The same for the ``text`` / ``title`` of a control that shows its style's item.
*   Rich: every ``text`` setting, constants included. An element that writes a rich format and
    sets no text this parser can see (a script assigns it, the user types it) is reported on the
    ``textFormat:`` line instead.
*   Plain: nothing.
*   A reported line is exempt when it carries a comment ``// markup: <reason>`` itself; the
    reason may not be empty.

``unformatted_text_lines`` returns the 1-based line of every such report.

``chained_arg_lines`` serves a second check, TXT-002 (``qml_arg_chain`` in rules.json): it
returns the line of every ``.arg(a).arg(b)`` chain in a ``.qml`` or ``.js`` file, which must be one
``.arg(a, b)`` call since Qt 6.12, so a substituted text that holds ``%1`` is not substituted again.
"""

from __future__ import annotations

import re
from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass, field

# How a text type renders its text when no textFormat is written. Label inherits Text; TextArea
# inherits TextEdit, which defaults to PlainText in Qt 6.
PLAIN, AUTO, RICH = "plain", "auto", "rich"
BASE_KINDS: Mapping[str, str] = {"Text": AUTO, "Label": AUTO, "TextEdit": PLAIN, "TextArea": PLAIN}
_RANK = {PLAIN: 0, AUTO: 1, RICH: 2}
# Controls that show a string through an item of their style, which is a Text without a textFormat
# (AutoText) in the Basic style the app uses (src/Desktop/cpp/main.cpp): the property that holds
# the string, and the item that shows it. Writing that item on the element itself (e.g.
# "contentItem: Text { textFormat: Text.PlainText; text: control.text }") replaces the style's
# AutoText item; the replacement is then checked as a Text. A ToolTip element is listed; the
# attached ToolTip.text is not read here, a Desktop test bans it (audit 2026-12-06, RV-T6).
# The buttons, delegates and menu items show their text with an IconLabel, whose Text is AutoText
# as well (review 2026-12-16). A ComboBox is not listed: it shows displayText in a TextField, which
# renders plain text.
CONTROL_KINDS: Mapping[str, tuple[str, str]] = {
    "CheckBox": ("text", "contentItem"), "RadioButton": ("text", "contentItem"),
    "Switch": ("text", "contentItem"), "ToolTip": ("text", "contentItem"),
    "Dialog": ("title", "header"), "GroupBox": ("title", "label"),
    **{name: ("text", "contentItem") for name in (
        "Button", "RoundButton", "ToolButton", "TabButton", "ItemDelegate", "CheckDelegate",
        "RadioDelegate", "SwitchDelegate", "SwipeDelegate", "MenuItem", "MenuBarItem")}}
# What component_formats records for a component whose root is such a control: the property, the
# item, and PLAIN when the component replaces that item, else AUTO.
ControlFormat = tuple[str, str, str]

# The exception comment, written on the text: line: "// markup: <reason>".
_MARKER = re.compile(r"^//\s*markup:\s*\S")
# A statement of an element that sets one of the two properties. "textFormat" is tried first so
# "text" never matches its prefix; \b keeps textColor:, text.length and the like out.
_PROPERTY = re.compile(r"(textFormat|text)\b[ \t]*:(?!:)")
# A statement of an element that sets a control's title or one of the items CONTROL_KINDS names.
_CONTROL_PROPERTY = re.compile(r"(title|contentItem|header|label)\b[ \t]*:(?!:)")
# A textFormat value that is exactly the plain or the auto format.
_PLAIN_TEXT = re.compile(r"^(?:[A-Za-z_]\w*\.)*PlainText$")
_AUTO_TEXT = re.compile(r"^(?:[A-Za-z_]\w*\.)*AutoText$")
_ID = re.compile(r"id[ \t]*:[ \t]*([A-Za-z_]\w*)\b(?![ \t]*[.(\[])")
_ALIAS = re.compile(r"(?:(?:readonly|default|required)\s+)*property\s+alias\s+\w+\s*:\s*"
                    r"([A-Za-z_]\w*)\.text\b(?![\w.(\[])")
# Statements of a PropertyChanges or Binding element.
_TARGET = re.compile(r"target[ \t]*:[ \t]*([A-Za-z_]\w*)\b(?![ \t]*[.(\[])")
_NAMED_PROPERTY = re.compile(r"property[ \t]*:(?!:)")
_VALUE = re.compile(r"value[ \t]*:(?!:)")
_DOTTED = re.compile(r"([A-Za-z_]\w*)\.(textFormat|text)[ \t]*:(?!:)")
_SETTERS = frozenset({"PropertyChanges", "Binding"})
_BINDING_ON = re.compile(r"(?:^|[\s;{}\[,])Binding\s+on\s+(textFormat|text)\s*$")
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


def format_kind(value: str) -> str:
    """PLAIN, AUTO or RICH for a written ``textFormat`` value (strings blanked): only the exact
    enum name is plain or auto; anything else may yield a rich format."""
    if _PLAIN_TEXT.match(value):
        return PLAIN
    return AUTO if _AUTO_TEXT.match(value) else RICH


@dataclass(frozen=True)
class _Setting:
    """One statement that sets a text or a textFormat."""

    line: int  # 1-based line of the statement
    value: str  # its value, strings blanked
    marked: bool  # the line carries "// markup: <reason>"

    @property
    def constant(self) -> bool:
        return bool(_CONSTANT.match(self.value))

    @property
    def kind(self) -> str:
        return format_kind(self.value)


@dataclass
class _Frame:
    element: str | None
    parent: "_Frame | None" = None
    identifier: str | None = None
    # Its own text: and textFormat: statements.
    texts: list[_Setting] = field(default_factory=list)
    formats: list[_Setting] = field(default_factory=list)
    # Its own title: statements, and the items among contentItem / header / label it writes.
    titles: list[_Setting] = field(default_factory=list)
    replaced: set[str] = field(default_factory=set)
    # The inline component ("component Name: Text {") this element is the root of.
    component: str | None = None
    # PropertyChanges / Binding: the target id, the Binding's property name, its value:
    # statements, and its "<id>.text: <binding>" and "<id>.textFormat: <value>" statements.
    target: str | None = None
    bound_property: str | None = None
    values: list[_Setting] = field(default_factory=list)
    dotted: list[tuple[_Setting, str]] = field(default_factory=list)
    dotted_formats: list[_Setting] = field(default_factory=list)
    # (setting, id) of every "property alias <name>: <id>.text" among its statements.
    aliases: list[tuple[_Setting, str]] = field(default_factory=list)
    # "Binding on text { value: ... }" / "Binding on textFormat { ... }": the property of the
    # enclosing element it sets.
    on_property: str | None = None


@dataclass
class _QmlFile:
    frames: list[_Frame]
    root: _Frame | None


def _marked(comments: list[str]) -> bool:
    return any(_MARKER.match(comment) for comment in comments)


def _last(element: str | None) -> str:
    return (element or "").rsplit(".", 1)[-1]


def _strongest(kinds: Iterable[str | None]) -> str | None:
    found = [kind for kind in kinds if kind is not None]
    return max(found, key=_RANK.__getitem__) if found else None


def _open(masked: str, brace: int, stack: list[_Frame]) -> _Frame:
    parent = stack[-1] if stack else None
    element = element_before(masked, brace)
    head = masked[max(0, brace - 200):brace]
    frame = _Frame(element, parent)
    if element is None:
        binding = _BINDING_ON.search(head)
        frame.on_property = binding.group(1) if binding else None
    else:
        inline = re.search(_INLINE_COMPONENT + re.escape(element) + r"\s*$", head)
        frame.component = inline.group(1) if inline else None
    return frame


def _statement(frame: _Frame, text: str, masked: str, index: int, line: int, marked: bool) -> int:
    """Reads the statement of ``frame`` that starts at ``index``; returns where scanning goes on,
    or -1 when it is none of the statements this parser reads. ``marked`` says whether the line
    carries the markup marker."""

    def setting(start: int) -> _Setting:
        return _Setting(line + 1, masked[start:value_end(masked, start)].strip(), marked)

    hit = _PROPERTY.match(masked, index)
    if hit and frame.element is not None:
        (frame.formats if hit.group(1) == "textFormat" else frame.texts).append(setting(hit.end()))
        return hit.end()
    if frame.element is not None:
        hit = _ID.match(masked, index)
        if hit:
            frame.identifier = hit.group(1)
            return hit.end()
        hit = _ALIAS.match(masked, index)
        if hit:
            frame.aliases.append((_Setting(line + 1, hit.group(1) + ".text", marked), hit.group(1)))
            return hit.end()
        hit = _CONTROL_PROPERTY.match(masked, index)
        if hit:
            if hit.group(1) == "title":
                frame.titles.append(setting(hit.end()))
            else:
                frame.replaced.add(hit.group(1))
            return hit.end()
    if _last(frame.element) in _SETTERS or frame.on_property:
        hit = _VALUE.match(masked, index)
        if hit:
            frame.values.append(setting(hit.end()))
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
        hit = _DOTTED.match(masked, index)
        if hit:
            if hit.group(2) == "textFormat":
                frame.dotted_formats.append(setting(hit.end()))
            else:
                frame.dotted.append((setting(hit.end()), hit.group(1)))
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
        if statement_start and stack and (stack[-1].element is not None or stack[-1].on_property):
            resume = _statement(stack[-1], text, masked, index, line, _marked(comments.get(line, [])))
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


def _default_kind(element: str | None, kinds: Mapping[str, str]) -> str | None:
    """How a text type renders its text when it writes no textFormat; None for any other type."""
    name = _last(element)
    return BASE_KINDS.get(name, kinds.get(name))


def _kind_of(frame: _Frame | None, kinds: Mapping[str, str]) -> str | None:
    """How a text-type element renders its text (its own textFormat, else its type's); None when
    it is not a text type."""
    if frame is None or frame.element is None:
        return None
    default = _default_kind(frame.element, kinds)
    if default is None:
        return None
    return _strongest(setting.kind for setting in frame.formats) or default


def _control_of(frame: _Frame | None, controls: Mapping[str, ControlFormat]) -> ControlFormat | None:
    """(property, item, kind) of a control element (CONTROL_KINDS, or a component rooted in one):
    PLAIN when it or the component it uses writes the item that shows the string, else AUTO;
    None when it is no such control."""
    if frame is None or frame.element is None:
        return None
    name = _last(frame.element)
    if name in CONTROL_KINDS:
        prop, item = CONTROL_KINDS[name]
        inherited = AUTO
    elif name in controls:
        prop, item, inherited = controls[name]
    else:
        return None
    return prop, item, PLAIN if item in frame.replaced else inherited


def _resolve_controls(roots: Sequence[tuple[str, _Frame | None]],
                      known: Mapping[str, ControlFormat]) -> dict[str, ControlFormat]:
    """``known`` plus the ControlFormat of each component of ``roots`` rooted in a control, through
    other components to a fixed point. Two components of one name take the AutoText one."""
    controls = dict(known)
    changed = True
    while changed:
        changed = False
        for name, root in roots:
            found = _control_of(root, controls)
            if found is not None and (name not in controls or _RANK[found[2]] > _RANK[controls[name][2]]):
                controls[name] = found
                changed = True
    return controls


def _resolve(roots: Sequence[tuple[str, _Frame | None]], known: Mapping[str, str]) -> dict[str, str]:
    """``known`` plus how each component of ``roots`` (name, root element) renders: what its root
    renders, through other components to a fixed point. Two components of one name take the
    richer kind."""
    kinds = dict(known)
    changed = True
    while changed:
        changed = False
        for name, root in roots:
            kind = _kind_of(root, kinds)
            if kind is not None and _RANK[kind] > _RANK.get(kinds.get(name, ""), -1):
                kinds[name] = kind
                changed = True
    return kinds


def component_formats(sources: Iterable[tuple[str, str]]) -> dict[str, str | ControlFormat]:
    """{component name: PLAIN, AUTO or RICH} for every component among ``sources`` (component
    name, file text) whose root element is a text type: how a ``text`` given where it is used is
    rendered when the user writes no ``textFormat``; and {component name: ControlFormat} for every
    component whose root is a control of CONTROL_KINDS."""
    roots = [(name, _parse(source).root) for name, source in sources]
    texts: dict[str, str | ControlFormat] = dict(_resolve(roots, {}))
    for name, found in _resolve_controls(roots, {}).items():
        texts.setdefault(name, found)
    return texts


def unformatted_text_lines(text: str, text_types: Iterable[str] | Mapping[str, str | ControlFormat] = (),
                           markup_needs_reason: bool = True) -> list[int]:
    """1-based lines of every text setting that renders as AutoText and is no constant, every
    text setting that renders as rich text, every ``textFormat`` set from outside its element
    that is not plain, and the rich ``textFormat:`` line of an element whose text nothing here
    sets - each unless its line carries ``// markup: <reason>``. ``text_types`` is
    ``component_formats`` of the scanned tree (a plain set of names counts each as AutoText).
    ``markup_needs_reason=False`` drops the reports about rich formats and keeps the AutoText
    ones (a vendored directory that carries no markers of its own). A control of CONTROL_KINDS that
    shows its style's AutoText item is reported like an AutoText Text, on its own ``text:`` or
    ``title:`` line."""
    parsed = _parse(text)
    given = dict(text_types) if isinstance(text_types, Mapping) else dict.fromkeys(text_types, AUTO)
    inline = {frame.component: frame for frame in parsed.frames if frame.component}
    kinds = _resolve(list(inline.items()), {name: kind for name, kind in given.items()
                                            if name not in inline and isinstance(kind, str)})
    controls = _resolve_controls(list(inline.items()), {name: kind for name, kind in given.items()
                                                        if name not in inline and not isinstance(kind, str)})
    by_id = {frame.identifier: frame for frame in parsed.frames if frame.identifier}
    found: list[int] = []
    texted: set[int] = set()

    def text_set(target: _Frame | None, settings: Sequence[_Setting]) -> None:
        kind = _kind_of(target, kinds)
        if kind is None or not settings:
            return
        texted.add(id(target))
        found.extend(setting.line for setting in settings if not setting.marked and (
            (kind == RICH and markup_needs_reason) or (kind == AUTO and not setting.constant)))

    def format_set(settings: Sequence[_Setting]) -> None:
        if markup_needs_reason:
            found.extend(setting.line for setting in settings if not setting.marked and setting.kind != PLAIN)

    for frame in parsed.frames:
        text_set(frame, frame.texts)
        control = _control_of(frame, controls)
        if control is not None and control[2] == AUTO:
            shown = frame.titles if control[0] == "title" else frame.texts
            found.extend(setting.line for setting in shown if not setting.marked and not setting.constant)
        setter = _last(frame.element)
        if setter == "PropertyChanges":
            text_set(by_id.get(frame.target or ""), frame.texts)
            format_set(frame.formats)
        if setter == "Binding" and frame.bound_property == "text":
            text_set(by_id.get(frame.target or ""), frame.values)
        if setter == "Binding" and frame.bound_property == "textFormat":
            format_set(frame.values)
        if frame.on_property == "text":
            text_set(frame.parent, frame.values)
        if frame.on_property == "textFormat":
            format_set(frame.values)
        for setting, target in frame.dotted + frame.aliases:
            text_set(by_id.get(target), [setting])
        format_set(frame.dotted_formats)
    if markup_needs_reason:
        for frame in parsed.frames:
            if id(frame) not in texted and _kind_of(frame, kinds) is not None:
                found.extend(setting.line for setting in frame.formats
                             if not setting.marked and setting.kind == RICH)
    return sorted(found)


def component_sources(files: Mapping[str, str]) -> list[tuple[str, str]]:
    """``(component name, text)`` for each ``{relative path: text}`` of a ``.qml`` file."""
    return [(path.replace("\\", "/").rsplit("/", 1)[-1][:-len(".qml")], text)
            for path, text in files.items() if path.lower().endswith(".qml")]


# --- TXT-002: one arg() call, not a chain -------------------------------------------------------
_ARG_CALL = re.compile(r"\.arg\(")
_NEXT_ARG_CALL = re.compile(r"\s*\.arg\(")


def _closing_paren(masked: str, opening: int) -> int:
    """The index of the bracket that closes the one at ``opening``, or -1."""
    depth = 0
    for index in range(opening, len(masked)):
        char = masked[index]
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
            if depth == 0:
                return index
    return -1


def chained_arg_lines(text: str) -> list[int]:
    """The 1-based line of every chain of ``.arg(...)`` calls, such as
    ``qsTr("%1 %2").arg(name).arg(count)``: each call substitutes again in what the calls before it
    produced, so a name, a note or any other text that holds ``%1`` or ``%2`` breaks the sentence.
    ``.arg(name, count)`` (QML, Qt 6.12) substitutes once. Comments and string contents are masked
    first (``mask``), so an ``.arg(`` inside them is not a call; white space and line breaks between
    two calls still make a chain. A chain is reported once, on the line of its first ``.arg``. Not
    read: code inside a template string's ``${...}`` (masked as string contents) and a regular
    expression literal that holds a bracket."""
    masked, _ = mask(text)
    found: list[int] = []
    position = 0
    while (call := _ARG_CALL.search(masked, position)) is not None:
        end = _closing_paren(masked, call.end() - 1)
        if end < 0:
            break
        chained = False
        while (following := _NEXT_ARG_CALL.match(masked, end + 1)) is not None:
            chained = True
            end = _closing_paren(masked, following.end() - 1)
            if end < 0:
                break
        if chained:
            found.append(masked.count("\n", 0, call.start()) + 1)
        if end < 0:
            break
        position = end + 1 if chained else call.end()
    return found
