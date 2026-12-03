#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Tests for qml_text.py, the parser behind the TXT-001 check (audit 2026-12-02, N2-1).

A Text or Label renders its text as AutoText unless it says otherwise, so a bound string holding
<img> or <a> markup is drawn as rich text. The parser must report every Text or Label whose text:
is bound to anything but a constant and that sets no textFormat:, and nothing else: constants,
other element types, child elements, comments and strings are not such bindings. Since audit
2026-12-02 L-3 it also reads components whose root is such a Text, the text set through an alias,
PropertyChanges or Binding, a textFormat that only spells out AutoText, and a value written on the
line after the colon. selftest.py covers how check.py wires the parser into the gate.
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
    def test_any_text_format_on_the_element_itself_settles_it(self):
        for format_line in ("textFormat: Text.PlainText", "textFormat: Text.StyledText",
                            "textFormat: root.format"):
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
        for element in ("TextEdit", "TextArea", "TextField", "Button", "CheckBox", "Rectangle",
                        "AppButton", "TextInput", "Labelled"):
            with self.subTest(element=element):
                self.assertEqual([], lines(element + " {\n    text: name\n}\n"))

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

    def test_a_component_whose_root_is_an_unformatted_text_is_a_text_type(self):
        self.assertEqual({"FieldLabel", "AutoCaption", "Kicker"},
                         set(qml_text.text_component_types(self.SOURCES)))
        self.assertEqual([("FieldLabel", "x")], qml_text.component_sources({"a/b/FieldLabel.qml": "x",
                                                                            "a/notes.js": "y"}))

    def test_its_users_are_checked_like_a_text(self):
        types = qml_text.text_component_types(self.SOURCES)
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
