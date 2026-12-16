#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Tests for qml_text.py, the parser behind the TXT-001 check (audit 2026-12-02, N2-1).

A Text or Label renders its text as AutoText unless it says otherwise, so a bound string holding
<img> or <a> markup is drawn as rich text. The parser must report every Text or Label whose text:
is bound to anything but a constant and that sets no textFormat:, and nothing else: constants,
other element types, child elements, comments and strings are not such bindings. Since audit
2026-12-02 L-3 it also reads components whose root is such a Text, the text set through an alias,
PropertyChanges or Binding, a textFormat that only spells out AutoText, and a value written on the
line after the colon. Since audit 2026-12-06 N2-1 only PlainText settles a binding: a rich format
(RichText, StyledText, MarkdownText, or any expression that can yield one) needs
"// markup: <reason>" on the text: line, TextEdit and TextArea included. selftest.py covers how
check.py wires the parser into the gate.
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import qml_text  # noqa: E402  (beside this file, not an installed package)


def lines(source: str) -> list[int]:
    return qml_text.unformatted_text_lines(source)


class ConstantTextTests(unittest.TestCase):
    def test_a_string_or_qstr_of_strings_needs_no_text_format(self):
        for value in ('qsTr("Save")', '"Save"', "'Save'", '""', 'qsTr("Save", "toolbar")',
                      'qsTranslate("Main", "Save")', 'qsTr("a; b { c } // d")', 'qsTr("Save");'):
            with self.subTest(value=value):
                self.assertEqual([], lines("Text {\n    text: " + value + "\n}\n"))

    def test_string_literals_joined_across_lines_are_a_constant(self):
        for value in ('qsTr("first sentence."\n               + "second sentence.")',
                      '"a" +\n          "b"', 'qsTr("a" + \'b\', "ctx")', '"a"\n        + "b"',
                      '"\\u2713 " + qsTr("Installed")', 'qsTr("a") + "\\n" + qsTr("b")'):
            with self.subTest(value=value):
                self.assertEqual([], lines("Text {\n    text: " + value + "\n    color: \"red\"\n}\n"))

    def test_a_constant_on_a_single_line_element_needs_no_text_format(self):
        self.assertEqual([], lines('Label { id: title; text: qsTr("Title"); color: "red" }\n'))


class BoundTextTests(unittest.TestCase):
    def test_every_kind_of_binding_is_reported_on_its_text_line(self):
        for value in ("model.name", 'qsTr("%1").arg(name)', 'qsTr("a") + name', "root.title",
                      "cond ? qsTr(\"a\") : qsTr(\"b\")", "{ return name }", "`${name}`",
                      'qsTr("a") /* + name */ + name', "String(count)"):
            with self.subTest(value=value):
                self.assertEqual([3], lines("Item {\n    Text {\n        text: " + value + "\n    }\n}\n"))

    def test_a_constant_continued_on_the_next_line_is_a_binding(self):
        self.assertEqual([2], lines('Text {\n    text: qsTr("Total")\n        + count\n}\n'))
        self.assertEqual([2], lines('Text {\n    text: busy ?\n        qsTr("a") : qsTr("b")\n}\n'))
        self.assertEqual([2], lines('Text {\n    text: qsTr("a")\n        .arg(name)\n}\n'))
        self.assertEqual([2], lines('Text {\n    text: qsTr("a",\n               name)\n}\n'))

    def test_label_and_qualified_names_are_text_elements(self):
        for element in ("Label", "T.Label", "QQC2.Label", "Text", "QtQuick.Text"):
            with self.subTest(element=element):
                self.assertEqual([2], lines(element + " {\n    text: name\n}\n"))

    def test_elements_as_binding_values_and_list_members_are_found(self):
        self.assertEqual([3], lines("Button {\n    contentItem: Label {\n        text: control.text\n    }\n}\n"))
        self.assertEqual([2], lines("ListView {\n    delegate: Text { text: modelData }\n}\n"))
        self.assertEqual([2, 2], lines("Item {\n    data: [Text { text: a }, Label { text: b }]\n}\n"))
        self.assertEqual([4], lines("Item {\n    component Caption: Text {\n        color: \"red\"\n"
                                    "        text: caption\n    }\n}\n"))

    def test_a_root_element_after_imports_and_a_brace_on_its_own_line_are_found(self):
        source = "import QtQuick\nimport QtQuick.Controls\n\nText\n{\n    text: name\n}\n"
        self.assertEqual([6], lines(source))
        self.assertEqual([1], lines("Text { id: t; text: name }"))

    def test_crlf_files_report_the_same_lines(self):
        self.assertEqual([3], lines("Item {\r\n    Text {\r\n        text: name\r\n    }\r\n}\r\n"))

    def test_a_statement_after_a_nested_block_is_still_the_elements(self):
        source = ("Text {\n    Behavior on opacity { NumberAnimation { duration: 90 } }\n"
                  "    MouseArea { anchors.fill: parent }\n    text: name\n}\n")
        self.assertEqual([4], lines(source))


class TextFormatTests(unittest.TestCase):
    def test_plain_text_on_the_element_itself_settles_it(self):
        for format_line in ("textFormat: Text.PlainText", "textFormat: Label.PlainText", "textFormat: PlainText",
                            "textFormat:\n        Text.PlainText"):
            with self.subTest(format_line=format_line):
                self.assertEqual([], lines("Text {\n    text: name\n    " + format_line + "\n}\n"))
                self.assertEqual([], lines("Text {\n    " + format_line + "\n    text: name\n}\n"))
        self.assertEqual([], lines("Label { text: name; textFormat: Text.PlainText }\n"))

    def test_a_childs_text_format_does_not_cover_its_parent_nor_the_reverse(self):
        self.assertEqual([2], lines("Text {\n    text: name\n    Label { textFormat: Text.PlainText }\n}\n"))
        self.assertEqual([3], lines("Text {\n    textFormat: Text.PlainText\n    Text { text: name }\n}\n"))

    def test_a_text_format_named_in_a_script_block_or_attached_property_does_not_count(self):
        self.assertEqual([2], lines("Text {\n    text: name\n    Component.onCompleted: { textFormat: 1 }\n}\n"))
        self.assertEqual([2], lines("Text {\n    text: name\n    Accessible.textFormat: Text.PlainText\n}\n"))


class NotATextBindingTests(unittest.TestCase):
    def test_other_element_types_are_not_checked(self):
        # A Button shows its text in AutoText and is a control (ControlTextTests); AppButton is not
        # known here as a component, so it is not one.
        for element in ("TextField", "ComboBox", "Rectangle", "AppButton", "TextInput", "Labelled"):
            with self.subTest(element=element):
                self.assertEqual([], lines(element + " {\n    text: name\n}\n"))
                self.assertEqual([], lines(element + " {\n    text: name\n    textFormat: Text.RichText\n}\n"))

    def test_text_edit_and_text_area_render_plain_text_unless_told_otherwise(self):
        for element in ("TextEdit", "TextArea", "T.TextArea"):
            with self.subTest(element=element):
                self.assertEqual([], lines(element + " {\n    text: name\n}\n"))
                self.assertEqual([], lines(element + " {\n    text: name\n    textFormat: TextEdit.PlainText\n}\n"))

    def test_lower_case_blocks_and_script_objects_are_not_elements(self):
        self.assertEqual([], lines("Item {\n    function f() {\n        var o = { text: name }\n    }\n}\n"))
        self.assertEqual([], lines("Item {\n    onClicked: {\n        if (a) {\n            text: name\n"
                                   "        }\n    }\n}\n"))
        self.assertEqual([], lines("Text {\n    textFormat: Text.PlainText\n    states: State {\n"
                                   "        PropertyChanges { target: t; text: name }\n    }\n}\n"))

    def test_other_properties_and_attached_text_are_not_the_text_property(self):
        self.assertEqual([], lines("Text {\n    ToolTip.text: name\n    textColor: name\n"
                                   "    property string text2: name\n    Accessible.name: text\n}\n"))

    def test_comments_and_strings_hold_no_code(self):
        self.assertEqual([], lines("Text {\n    // text: name\n    /* text: name\n       Label { text: x } */\n}\n"))
        self.assertEqual([], lines('Item {\n    property string s: "Text { text: name }"\n}\n'))
        self.assertEqual([], lines("Item {\n    property string s: 'Label { text: name }'\n}\n"))
        self.assertEqual([], lines("Item {\n    property string s: `Text { text: ${name} }`\n}\n"))


class MarkupMarkerTests(unittest.TestCase):
    def test_a_marker_with_a_reason_on_the_text_line_exempts_that_line(self):
        self.assertEqual([], lines("Text {\n    text: notes // markup: release notes are our own HTML\n}\n"))
        self.assertEqual([], lines("Text {\n    text: notes //markup:ours\n}\n"))

    def test_a_marker_without_reason_or_on_another_line_exempts_nothing(self):
        self.assertEqual([2], lines("Text {\n    text: notes // markup:\n}\n"))
        self.assertEqual([2], lines("Text {\n    text: notes // markup ours\n}\n"))
        self.assertEqual([3], lines("Text {\n    // markup: ours\n    text: notes\n}\n"))
        self.assertEqual([2], lines('Text {\n    text: notes + "// markup: ours"\n}\n'))

    def test_a_marker_exempts_only_its_own_element(self):
        source = ("Item {\n    Text { text: notes // markup: our HTML\n    }\n"
                  "    Text { text: name }\n}\n")
        self.assertEqual([4], lines(source))


class RichFormatTests(unittest.TestCase):
    # Audit 2026-12-06, N2-1: any written format but PlainText used to settle the binding, so a
    # rich one never had to say why; TextEdit and TextArea were never read.
    RICH = ("Text.RichText", "Text.StyledText", "Text.MarkdownText", "cond ? Text.RichText : Text.PlainText",
            "root.format", "1")

    def test_a_rich_format_needs_a_marker_on_the_text_line(self):
        for value in self.RICH:
            with self.subTest(value=value):
                self.assertEqual([2], lines("Text {\n    text: name\n    textFormat: " + value + "\n}\n"))
                self.assertEqual([3], lines("Text {\n    textFormat: " + value + "\n    text: name\n}\n"))
                self.assertEqual([], lines("Text {\n    text: name // markup: escaped by highlight()\n"
                                           "    textFormat: " + value + "\n}\n"))

    def test_a_rich_constant_needs_a_marker_too(self):
        self.assertEqual([2], lines('Text {\n    text: qsTr("<b>Note</b>")\n    textFormat: Text.StyledText\n}\n'))
        self.assertEqual([], lines('Text {\n    text: qsTr("<b>Note</b>") // markup: our own constant\n'
                                   "    textFormat: Text.StyledText\n}\n"))

    def test_a_marker_on_the_text_format_line_does_not_cover_the_text_line(self):
        self.assertEqual([2], lines("Text {\n    text: name\n    textFormat: Text.RichText // markup: ours\n}\n"))

    def test_a_text_edit_or_text_area_with_a_rich_or_auto_format_is_checked(self):
        for element in ("TextEdit", "TextArea", "T.TextArea"):
            with self.subTest(element=element):
                self.assertEqual([3], lines("Item {\n    " + element + " {\n        text: body\n"
                                            "        textFormat: iconed ? TextEdit.RichText : TextEdit.PlainText\n"
                                            "    }\n}\n"))
                self.assertEqual([2], lines(element + " {\n    text: body\n    textFormat: TextEdit.AutoText\n}\n"))
                self.assertEqual([], lines(element + ' {\n    text: "a"\n    textFormat: TextEdit.AutoText\n}\n'))
                self.assertEqual([], lines(element + " {\n    text: body // markup: our own HTML\n"
                                           "    textFormat: TextEdit.RichText\n}\n"))

    def test_a_rich_element_whose_text_is_not_set_here_is_reported_on_its_format_line(self):
        # A script assigns the text, or the user types it (a rich TextArea takes pasted markup).
        self.assertEqual([2], lines("TextArea {\n    textFormat: TextEdit.RichText\n}\n"))
        self.assertEqual([], lines("TextArea {\n    textFormat: TextEdit.RichText // markup: our own editor\n}\n"))
        self.assertEqual([], lines("TextArea {\n    textFormat: TextEdit.AutoText\n}\n"))
        # Set through an alias: the alias line needs the reason, not the format line.
        self.assertEqual([2], lines("Item {\n    property alias body: note.text\n"
                                    "    Text {\n        id: note; textFormat: Text.StyledText\n    }\n}\n"))

    def test_a_rich_format_set_from_outside_the_element_is_reported_on_its_line(self):
        source = ("Item {\n    Text { id: t; textFormat: Text.PlainText; text: name }\n    states: State {\n"
                  "        PropertyChanges { target: t; textFormat: Text.RichText }\n"
                  "        PropertyChanges { t.textFormat: Text.StyledText }\n"
                  "        PropertyChanges { target: t; textFormat: Text.PlainText }\n    }\n"
                  "    Binding { target: t; property: \"textFormat\"; value: rich ? 1 : 0 }\n"
                  "    Binding { target: t; property: \"color\"; value: name }\n"
                  "    Text {\n        textFormat: Text.PlainText\n        Binding on textFormat { value: format }\n    }\n}\n")
        self.assertEqual([4, 5, 8, 12], lines(source))
        marked = source.replace("Text.RichText }", "Text.RichText } // markup: ours")
        self.assertEqual([5, 8, 12], lines(marked))

    def test_a_text_set_elsewhere_on_a_rich_element_needs_the_marker_where_it_is_set(self):
        source = ("Item {\n    Text { id: t; textFormat: Text.RichText }\n"
                  "    Binding { target: t; property: \"text\"; value: name }\n}\n")
        self.assertEqual([3], lines(source))
        self.assertEqual([], lines(source.replace("value: name }", "value: name } // markup: ours")))

    def test_without_the_markup_rule_only_auto_text_is_reported(self):
        source = ("Item {\n    Text { text: name; textFormat: Text.StyledText }\n    Text { text: name }\n"
                  "    TextArea { textFormat: TextEdit.RichText }\n}\n")
        self.assertEqual([2, 3, 4], lines(source))
        self.assertEqual([3], qml_text.unformatted_text_lines(source, markup_needs_reason=False))


class NextLineValueTests(unittest.TestCase):
    # Audit 2026-12-02, L-3: a value written on the line after "text:" was read as empty.
    def test_a_constant_on_the_line_after_the_colon_is_a_constant(self):
        self.assertEqual([], lines('Text {\n    text:\n        qsTr("Save")\n}\n'))
        self.assertEqual([], lines('Text {\n    text:\n        "a"\n        + "b"\n    color: "red"\n}\n'))

    def test_a_binding_on_the_line_after_the_colon_is_still_a_binding(self):
        self.assertEqual([2], lines("Text {\n    text:\n        model.name\n}\n"))


class AutoTextTests(unittest.TestCase):
    # Audit 2026-12-02, L-3: AutoText is the default spelt out; it does not settle anything.
    def test_auto_text_counts_as_no_text_format(self):
        for value in ("Text.AutoText", "Label.AutoText", "AutoText"):
            with self.subTest(value=value):
                self.assertEqual([2], lines("Text {\n    text: name\n    textFormat: " + value + "\n}\n"))
        self.assertEqual([], lines("Text {\n    text: name // markup: our own HTML\n    textFormat: Text.AutoText\n}\n"))


class WrapperComponentTests(unittest.TestCase):
    # Audit 2026-12-02, L-3: FieldLabel.qml is a Text; FieldLabel { text: field.label } was not read.
    SOURCES = (("FieldLabel", 'import QtQuick\n// a caption\nText {\n    color: "red"\n}\n'),
               ("PlainCaption", "Text {\n    textFormat: Text.PlainText\n}\n"),
               ("AutoCaption", "Label {\n    textFormat: Text.AutoText\n}\n"),
               ("Kicker", "FieldLabel {\n    font.bold: true\n}\n"),
               ("PlainKicker", "FieldLabel {\n    textFormat: Text.PlainText\n}\n"),
               ("Card", "Rectangle {\n    Text { text: \"x\" }\n}\n"))

    def test_a_component_renders_what_its_root_renders(self):
        self.assertEqual({"FieldLabel": "auto", "PlainCaption": "plain", "AutoCaption": "auto", "Kicker": "auto",
                          "PlainKicker": "plain"}, qml_text.component_formats(self.SOURCES))
        self.assertEqual([("FieldLabel", "x")], qml_text.component_sources({"a/b/FieldLabel.qml": "x",
                                                                            "a/notes.js": "y"}))

    def test_a_component_rooted_in_a_rich_text_or_an_editor_takes_its_kind(self):
        # Audit 2026-12-06, N2-1: the root's own rich format is what a user's text is rendered with.
        sources = (("Note", "Text {\n    textFormat: Text.StyledText // markup: users pass escaped text\n}\n"),
                   ("Editor", "TextArea {\n    color: \"red\"\n}\n"), ("RichEditor", "Editor {\n    textFormat: 1\n}\n"),
                   ("Twice", "Text {\n}\n"), ("Twice", "Text {\n    textFormat: Text.RichText\n}\n"))
        kinds = qml_text.component_formats(sources)
        self.assertEqual({"Note": "rich", "Editor": "plain", "RichEditor": "rich", "Twice": "rich"}, kinds)
        source = ("Item {\n    Note { text: name }\n    Editor { text: name }\n"
                  "    Editor { text: name; textFormat: TextEdit.MarkdownText }\n"
                  "    Note {\n        text: name // markup: escaped\n    }\n}\n")
        self.assertEqual([2, 4], qml_text.unformatted_text_lines(source, kinds))
        self.assertEqual([], qml_text.unformatted_text_lines(sources[0][1], kinds))

    def test_its_users_are_checked_like_a_text(self):
        types = qml_text.component_formats(self.SOURCES)
        source = ("Item {\n    FieldLabel { text: field.label }\n    PlainCaption { text: name }\n"
                  "    Kicker {\n        text: name\n    }\n    T.FieldLabel { text: qsTr(\"Name\") }\n"
                  "    FieldLabel { text: name; textFormat: Text.PlainText }\n    Card { text: name }\n}\n")
        self.assertEqual([2, 5], qml_text.unformatted_text_lines(source, types))
        self.assertEqual([], lines(source), "without the component types nothing here is a Text")

    def test_an_inline_component_is_a_text_type_in_its_own_file_and_shadows_a_file_of_its_name(self):
        source = ("Item {\n    component Caption: Text {\n        color: \"red\"\n    }\n"
                  "    component FieldLabel: Text {\n        textFormat: Text.PlainText\n    }\n"
                  "    Caption { text: name }\n    FieldLabel { text: name }\n}\n")
        self.assertEqual([8], qml_text.unformatted_text_lines(source, {"FieldLabel"}))


class TextSetElsewhereTests(unittest.TestCase):
    # Audit 2026-12-02, L-3: the text of a Text set through an alias, PropertyChanges or Binding.
    def test_an_alias_onto_an_unformatted_text_is_reported_on_the_alias_line(self):
        source = ("RowLayout {\n    property alias text: label.text\n    readonly property alias other: field.text\n"
                  "    Text { id: label }\n    TextField { id: field }\n}\n")
        self.assertEqual([2], lines(source))
        self.assertEqual([], lines(source.replace("Text { id: label }", "Text { id: label; textFormat: Text.PlainText }")))
        self.assertEqual([], lines(source.replace("label.text", "label.text // markup: our own HTML")))
        wrapped = "Item {\n    property alias caption: label.text\n    FieldLabel { id: label }\n}\n"
        self.assertEqual([2], qml_text.unformatted_text_lines(wrapped, {"FieldLabel"}))

    def test_property_changes_of_an_unformatted_text_are_reported(self):
        source = ("Item {\n    Text { id: t }\n    states: State {\n        PropertyChanges { target: t; text: name }\n"
                  "        PropertyChanges {\n            t.text: name\n        }\n"
                  "        PropertyChanges { target: t; text: qsTr(\"Done\") }\n    }\n}\n")
        self.assertEqual([4, 6], lines(source))
        self.assertEqual([], lines(source.replace("Text { id: t }", "Text { id: t; textFormat: Text.PlainText }")))
        self.assertEqual([], lines(source.replace("Text { id: t }", "TextField { id: t }")))

    def test_a_binding_of_the_text_of_an_unformatted_text_is_reported(self):
        source = ("Item {\n    Text { id: t }\n    Binding {\n        target: t\n        property: \"text\"\n"
                  "        value: name\n    }\n    Binding { target: t; property: \"color\"; value: name }\n"
                  "    Binding { t.text: name }\n    Text {\n        Binding on text { value: name }\n    }\n"
                  "    Label {\n        textFormat: Text.PlainText\n        Binding on text { value: name }\n    }\n}\n")
        self.assertEqual([6, 9, 11], lines(source))


class ControlTextTests(unittest.TestCase):
    # Audit 2026-12-06, RV-T6: in the Basic style these controls show their text or title with a
    # Text in AutoText, so a bound string holding markup is drawn as rich text. They have no
    # textFormat; replacing the item that shows the string is what makes them plain.
    # Review 2026-12-16 (section 4.4): the buttons, delegates and menu items show their text with an
    # IconLabel, whose Text is AutoText too (checked with Qt 6.12.1's Basic style).
    CONTROLS = (("CheckBox", "text", "contentItem"), ("RadioButton", "text", "contentItem"),
                ("Switch", "text", "contentItem"), ("ToolTip", "text", "contentItem"),
                ("T.RadioButton", "text", "contentItem"), ("Dialog", "title", "header"),
                ("GroupBox", "title", "label"), ("Button", "text", "contentItem"),
                ("T.Button", "text", "contentItem"), ("RoundButton", "text", "contentItem"),
                ("ToolButton", "text", "contentItem"), ("TabButton", "text", "contentItem"),
                ("ItemDelegate", "text", "contentItem"), ("CheckDelegate", "text", "contentItem"),
                ("RadioDelegate", "text", "contentItem"), ("SwitchDelegate", "text", "contentItem"),
                ("SwipeDelegate", "text", "contentItem"), ("MenuItem", "text", "contentItem"),
                ("MenuBarItem", "text", "contentItem"))

    def test_a_bound_text_or_title_of_a_control_is_reported(self):
        for element, prop, _ in self.CONTROLS:
            with self.subTest(element=element):
                self.assertEqual([3], lines(f"Item {{\n    {element} {{\n        {prop}: modelData.label\n    }}\n}}\n"))
                self.assertEqual([], lines(f"{element} {{\n    {prop}: qsTr(\"{prop}\")\n}}\n"), "a constant")
                self.assertEqual([], lines(f"{element} {{\n    {prop}: name // markup: escaped here\n}}\n"))

    def test_a_control_that_replaces_the_item_showing_its_string_is_checked_through_the_replacement(self):
        for element, prop, item in self.CONTROLS:
            with self.subTest(element=element):
                plain = (f"{element} {{\n    id: c\n    {prop}: name\n    {item}: Text {{\n"
                         f"        text: c.{prop}\n        textFormat: Text.PlainText\n    }}\n}}\n")
                self.assertEqual([], lines(plain))
                self.assertEqual([5], lines(plain.replace("        textFormat: Text.PlainText\n", "")))

    def test_only_the_controls_own_property_counts(self):
        # Dialog has no text property and a CheckBox's title is no shown string; a child's item
        # does not replace the control's.
        self.assertEqual([], lines("Dialog {\n    text: name\n}\n"))
        self.assertEqual([], lines("CheckBox {\n    title: name\n}\n"))
        self.assertEqual([2], lines("CheckBox {\n    text: name\n    Item { contentItem: Text {} }\n}\n"))
        self.assertEqual([], lines("Item {\n    ToolTip.text: name\n}\n"), "the attached ToolTip is banned elsewhere")
        # A ComboBox shows displayText in a TextField, which renders plain text; it has no text.
        self.assertEqual([], lines("ComboBox {\n    displayText: name\n}\n"))

    def test_a_component_rooted_in_a_control_passes_on_whether_it_replaced_the_item(self):
        sources = (("PlainBox", "CheckBox {\n    contentItem: Text { text: \"x\"; textFormat: Text.PlainText }\n}\n"),
                   ("BareDialog", "Dialog {\n    modal: true\n}\n"),
                   ("TitledDialog", "BareDialog {\n    header: Item {}\n}\n"),
                   ("Wrapped", "PlainBox {\n    checked: true\n}\n"))
        kinds = qml_text.component_formats(sources)
        self.assertEqual({"PlainBox": ("text", "contentItem", "plain"), "BareDialog": ("title", "header", "auto"),
                          "TitledDialog": ("title", "header", "plain"), "Wrapped": ("text", "contentItem", "plain")},
                         kinds)
        source = ("Item {\n    PlainBox { text: name }\n    BareDialog { title: name }\n"
                  "    TitledDialog { title: name }\n    Wrapped { text: name }\n"
                  "    BareDialog {\n        title: name\n        header: Label { text: name; textFormat: Text.PlainText }\n    }\n}\n")
        self.assertEqual([3], qml_text.unformatted_text_lines(source, kinds))


class ChainedArgTests(unittest.TestCase):
    """TXT-002 (Qt 6.12 adoption): a chain of .arg() calls substitutes again in what the calls
    before it put in; one .arg(a, b) call does not."""

    def test_a_chain_is_reported_on_the_line_of_its_first_call(self):
        self.assertEqual([1], qml_text.chained_arg_lines('t: qsTr("%1 %2").arg(a).arg(b)\n'))
        self.assertEqual([2], qml_text.chained_arg_lines('t: qsTr("%1 %2")\n    .arg(f(a, [1]))\n    .arg(b)\n'))
        self.assertEqual([1], qml_text.chained_arg_lines('t: x.arg(a).arg(b).arg(c)\n'))

    def test_a_comment_between_two_calls_still_makes_a_chain(self):
        self.assertEqual([1], qml_text.chained_arg_lines('t: x.arg(a) // first\n    .arg(b)\n'))

    def test_a_chain_inside_an_argument_is_found(self):
        self.assertEqual([1], qml_text.chained_arg_lines('t: x.arg(y.arg(a).arg(b))\n'))

    def test_one_call_strings_and_comments_are_not_chains(self):
        for source in ('t: qsTr("%1 %2").arg(a, b)\n', 't: "x.arg(1).arg(2)"\n', 't: 1 // .arg(1).arg(2)\n',
                       't: x.arg(a) + y.arg(b)\n', 't: x.arg(")").arg\n', "t: x.arg(a)\nu: y.arg(b)\n"):
            with self.subTest(source=source):
                self.assertEqual([], qml_text.chained_arg_lines(source))


class MaskTests(unittest.TestCase):
    def test_masking_keeps_offsets_lines_and_quotes(self):
        source = 'a: "x{y}" // c\nb: \'q\' /* d\ne */ f\n'
        masked, comments = qml_text.mask(source)
        self.assertEqual(len(source), len(masked))
        self.assertEqual(source.count("\n"), masked.count("\n"))
        self.assertEqual('a: "____"     \nb: \'_\'     \n     f\n', masked)
        self.assertEqual({0: ["// c"]}, comments)

    def test_an_escaped_quote_does_not_end_a_string(self):
        masked, _ = qml_text.mask('t: "a\\"{" + b\n')
        self.assertEqual('t: "____" + b\n', masked)


if __name__ == "__main__":
    unittest.main(verbosity=2)
