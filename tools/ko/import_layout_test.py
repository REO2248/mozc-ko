# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

import contextlib
import io
from pathlib import Path
import tempfile
import unittest

import import_layout


class LayoutImportTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        self.output = self.folder / "layouts"

    def write(self, name, source):
        path = self.folder / name
        path.write_text(source, encoding="utf-8")
        return path

    def convert(self, path, *extra):
        messages = io.StringIO()
        with contextlib.redirect_stdout(messages), contextlib.redirect_stderr(messages):
            code = import_layout.main([
                str(path), "--id", "example", "--output", str(self.output), *extra,
            ])
        return code, messages.getvalue()

    def result(self, kind):
        return (self.output / f"{kind}_example.textproto").read_text(encoding="utf-8")

    def test_libhangul_map_and_included_combinations(self):
        path = self.write("layout.xml", """
            <hangul-keyboard id="x" type="jamo">
              <name>새 자판</name>
              <map id="0">
                <item key="0x52" value="0x1101"/>
                <item key="0x6b" value="0x1161"/>
                <item key="0x5f" value="0x21"/>
              </map>
              <include file="rules.xml"/>
            </hangul-keyboard>
        """)
        self.write("rules.xml", """
            <combination id="0">
              <item first="0x1100" second="0x1109" result="0x11aa"/>
              <item first="0x11a8" second="0x11ba" result="0x11aa"/>
              <item first="0x1169" second="0x1161" result="0x116a"/>
            </combination>
        """)
        code, messages = self.convert(path)
        self.assertEqual(code, 0, messages)
        self.assertIn('name: "새 자판"', self.result("keymap"))
        self.assertIn('key: "Shift+KeyR" jamo: "Cㄲ"', self.result("keymap"))
        self.assertIn('key: "Shift+Minus" text: "!"', self.result("keymap"))
        automaton = self.result("automaton")
        self.assertIn("move_final: true", automaton)
        self.assertEqual(automaton.count('result: "TU+11AA"'), 1)
        self.assertIn('a: "VU+1169" b: "VU+1161" result: "VU+116A"', automaton)

    def test_libhangul_old_shared_initial(self):
        source = '''<hangul-keyboard type="jamo-yet"><map id="0">
              <item key="0x4b" value="0x111a"/>
              <item key="0x6d" value="0x1154"/>
            </map></hangul-keyboard>'''
        code, messages = self.convert(self.write("old.xml", source))
        self.assertEqual(code, 0, messages)
        self.assertIn('jamo: "CU+111A/U+11B6"', self.result("keymap"))
        self.assertIn('jamo: "LU+1154"', self.result("keymap"))
        self.assertIn("isolated_jamo: CONJOINING", self.result("automaton"))

    def test_nalgaeset_type_with_combinations(self):
        source = """<InputEntry>
             <InputSchemeSetting><KeyTable name="글쇠">
               <Key at="97" value="H3|G_"/>
               <Key at="65" value="H3|_G"/>
               <Key at="98" value="H3|A_"/>
               <Key at="99" value="0x203b"/>
             </KeyTable></InputSchemeSetting>
             <GeneratorSetting>
               <AutomataTable predefined="SEQUENTIAL" default="0"/>
               <UnitMixTable>
                 <UnitMix unit="JUNG" a="O_" b="A_" to="WA"/>
               </UnitMixTable>
             </GeneratorSetting>
            </InputEntry>"""
        code, messages = self.convert(self.write("sample.ist", source))
        self.assertEqual(code, 0, messages)
        self.assertIn('key: "KeyA" jamo: "LU+1100"', self.result("keymap"))
        self.assertIn('key: "Shift+KeyA" jamo: "TU+11A8"', self.result("keymap"))
        self.assertIn('key: "KeyC" text: "※"', self.result("keymap"))
        self.assertIn("order: STRICT", self.result("automaton"))
        self.assertIn('result: "VU+116A"', self.result("automaton"))

    def test_nalgaeset_key_with_separate_automaton(self):
        path = self.write("sample.key", """<KeyTable>
            <Key at="107" value="H2J|A_"/><Key at="114" value="H2|G_"/>
            </KeyTable>""")
        table = self.write("auto.xml", '<AutomataTable predefined="SEQUENTIAL"/>')
        code, messages = self.convert(path, "--nalgaeset-automaton", str(table))
        self.assertEqual(code, 0, messages)
        self.assertIn('key: "KeyR" jamo: "Cㄱ"', self.result("keymap"))
        self.assertIn('base: "dubeolsik"', self.result("automaton"))

    def test_rejects_unsupported_nalgaeset_expressions(self):
        for value in ("T ? H3|G_ : 0x20", "H3|0x1100", "H3|A", "C0|0x82"):
            with self.subTest(value=value):
                code, messages = self.convert(self.write(
                    "unsupported.key", f'<KeyTable><Key at="97" value="{value}"/></KeyTable>',
                ))
                self.assertEqual(code, 1)
                self.assertIn("KeyA", messages)
                self.assertFalse(self.output.exists())

    def test_rejects_custom_automata(self):
        path = self.write("sample.key", '<KeyTable><Key at="107" value="H3|G_"/></KeyTable>')
        table = self.write("auto.xml", '<AutomataTable><Automata value="1"/></AutomataTable>')
        code, messages = self.convert(path, "--nalgaeset-automaton", str(table))
        self.assertEqual(code, 1)
        self.assertIn("SEQUENTIAL", messages)
        self.assertFalse(self.output.exists())

    def test_rejects_external_reference_and_doctype(self):
        path = self.write("external.xml", """<hangul-keyboard type="jaso">
            <map id="0"><item key="0x70" value="0x1100"/></map>
            <include file="../outside.xml"/></hangul-keyboard>""")
        code, messages = self.convert(path)
        self.assertEqual(code, 1)
        self.assertIn("adjacent .xml filename", messages)
        path = self.write("doctype.xml", '<!DOCTYPE KeyTable><KeyTable/>')
        code, messages = self.convert(path)
        self.assertEqual(code, 1)
        self.assertIn("DOCTYPE", messages)

    def test_collision_does_not_overwrite_or_leave_new_automaton(self):
        self.output.mkdir()
        existing = self.output / "keymap_example.textproto"
        existing.write_text("original", encoding="utf-8")
        path = self.write("simple.key", '<KeyTable><Key at="97" value="H3|G_"/></KeyTable>')
        code, _ = self.convert(path)
        self.assertEqual(code, 1)
        self.assertEqual(existing.read_text(encoding="utf-8"), "original")
        self.assertFalse((self.output / "automaton_example.textproto").exists())


if __name__ == "__main__":
    unittest.main()
