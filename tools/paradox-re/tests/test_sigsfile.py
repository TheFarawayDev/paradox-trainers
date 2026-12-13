"""Tests of paradox_re.sigsfile: lossless sigs.ini round trips and the value encoding rules of
the trainer's sigs.cpp (ParseValue / EncodeValue / ApplyKey).

The shipped Supreme Ruler 2030 file is tested through the copy in tests/data/sr2030_sigs.ini, plus
any file named by PARADOX_RE_SIGS_INI and the repository's supremeruler2030/data/sigs.ini if present.
"""
import os
import tempfile
import unittest

import helpers
from paradox_re.sigsfile import (SigEntry, SigsFile, SigsFileError, divider, encode_value, format_line,
                                 parse_value)

DATA_COPY = os.path.join(helpers.TESTS_DIR, "data", "sr2030_sigs.ini")
REPO_SIGS = os.path.normpath(os.path.join(helpers.TOOL_ROOT, "..", "..", "supremeruler2030", "data",
                                          "sigs.ini"))


def shipped_files():
    out = [DATA_COPY]
    for p in (os.environ.get("PARADOX_RE_SIGS_INI"), REPO_SIGS):
        if p and os.path.isfile(p) and os.path.abspath(p) not in map(os.path.abspath, out):
            out.append(p)
    return out


def read_text(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", errors="surrogateescape")


class ValueEncodingTests(unittest.TestCase):
    def test_parse_value_bare(self):
        self.assertEqual(parse_value("  48 8B 05  "), "48 8B 05")
        self.assertEqual(parse_value("abc ; trailing comment"), "abc")
        self.assertEqual(parse_value("abc;not a comment"), "abc;not a comment")
        self.assertEqual(parse_value("; only a comment"), "")
        self.assertEqual(parse_value(""), "")

    def test_parse_value_quoted(self):
        self.assertEqual(parse_value('"a ; b"'), "a ; b")
        self.assertEqual(parse_value(r'"say \"hi\" \\ ok" ; comment'), r'say "hi" \ ok')
        self.assertEqual(parse_value('"unterminated'), "unterminated")

    def test_encode_round_trip(self):
        for v in ["", "plain text", "a ; b", "x;y", ' lead', 'trail ', '"quoted"', 'back\\slash "q"',
                  "[v1348 RVA 0x17C9020]"]:
            self.assertEqual(parse_value(encode_value(v)), v, v)
        self.assertEqual(encode_value("plain"), "plain")
        self.assertEqual(encode_value("a;b"), '"a;b"')
        self.assertEqual(encode_value("two\nlines"), "two lines")

    def test_format_line_layout(self):
        self.assertEqual(format_line("group", "Core"), "group    = Core")
        self.assertEqual(format_line("required", "1"), "required = 1")
        self.assertEqual(format_line("pattern", ""), "pattern  =")


class ShippedFileTests(unittest.TestCase):
    def test_round_trip_is_byte_exact(self):
        for path in shipped_files():
            with self.subTest(path=path):
                text = read_text(path)
                sf = SigsFile.parse(text)
                self.assertEqual(sf.dumps(), text)
                self.assertEqual(sf.warnings, [])

    def test_save_unchanged_is_byte_exact(self):
        for path in shipped_files():
            with self.subTest(path=path), tempfile.TemporaryDirectory(dir=helpers.WORK_DIR
                                                                      if os.path.isdir(helpers.WORK_DIR)
                                                                      else None) as d:
                sf = SigsFile.load(path)
                out = sf.save(os.path.join(d, "sigs.ini"))
                with open(path, "rb") as a, open(out, "rb") as b:
                    self.assertEqual(a.read(), b.read())

    def test_parsed_fields(self):
        sf = SigsFile.load(DATA_COPY)
        self.assertEqual(len(sf), 140)
        self.assertEqual(sf.names()[0], "world")
        w = sf["WORLD"]   # names are case-insensitive
        self.assertEqual(w.group, "Core")
        self.assertEqual(w.pattern, "4C 8D 25 ? ? ? ? 44 0F B6 1D ? ? ? ? 84 D2 0F 85")
        self.assertEqual(w.resolve, "+3 rip4")
        self.assertEqual(w.kind, "address")
        self.assertTrue(w.required)
        self.assertEqual(w.rva, 0)
        self.assertTrue(w.desc.startswith("World object base (CWorld;"))
        self.assertEqual(sf["ui_mode"].resolve, "+2 rip4+4")
        literals = [e for e in sf if e.rva]
        self.assertEqual(sorted(e.name for e in literals), ["peer_off_ack", "product_off_capacity"])
        for e in literals:
            self.assertEqual(e.pattern, "")
            self.assertTrue(e.is_value)
        self.assertGreater(sum(1 for e in sf if e.is_value), 10)
        self.assertIn("Core", sf.groups())
        self.assertTrue(sf.preamble[0].startswith("; Paradox signature file"))
        self.assertIn(divider("Core"), sf.lines())

    def test_edit_touches_only_changed_lines(self):
        text = read_text(DATA_COPY)
        sf = SigsFile.parse(text)
        sf["ui_mode"].pattern = "C7 05 ? ? ? ? 02 00 00 00"
        sf["ui_mode"].desc = "changed; with semicolon"
        before, after = text.split("\n"), sf.dumps().split("\n")
        self.assertEqual(len(before), len(after))
        diff = [(a, b) for a, b in zip(before, after) if a != b]
        self.assertEqual(diff, [
            ("desc     = UI/game-state mode dword (0 map editor, 1 front end, 2 in game) [v1348 RVA 0xE9BE70]",
             'desc     = "changed; with semicolon"'),
            ("pattern  = C7 05 ? ? ? ? 02 00 00 00 C7 05 ? ? ? ? 01 00 00 00",
             "pattern  = C7 05 ? ? ? ? 02 00 00 00"),
        ])
        again = SigsFile.parse(sf.dumps())
        self.assertEqual(again["ui_mode"].desc, "changed; with semicolon")
        self.assertEqual(again["ui_mode"].fields(), sf["ui_mode"].fields())

    def test_add_rva_and_remove(self):
        sf = SigsFile.load(DATA_COPY)
        sf["world"].rva = 0x1234
        sf.add(SigEntry("new_value", group="Core", desc="test entry", pattern="8B 81 ? ? ? ?",
                        resolve="+2 i32", kind="value", required=False))
        text = sf.dumps()
        self.assertIn("rva      = 0x1234\n", text)
        self.assertIn("\n\n[new_value]\ngroup    = Core\ndesc     = test entry\npattern  = 8B 81 ? ? ? ?\n"
                      "resolve  = +2 i32\nkind     = value\nrequired = 0\n", text)
        again = SigsFile.parse(text)
        names = again.names()
        self.assertEqual(names.index("new_value"), names.index("main_hwnd") + 1)  # end of group Core
        self.assertEqual(again["world"].rva, 0x1234)
        with self.assertRaises(SigsFileError):
            sf.add(SigEntry("new_value"))
        sf.remove("new_value")
        sf["world"].rva = 0
        self.assertEqual(sf.dumps(), read_text(DATA_COPY))

    def test_add_new_group_appends_divider(self):
        sf = SigsFile.load(DATA_COPY)
        sf.add(SigEntry("brand_new", group="Zeta", pattern="90 90", resolve=""))
        self.assertEqual(sf.lines()[-9:], [
            "", divider("Zeta"), "[brand_new]", "group    = Zeta", "desc     =", "pattern  = 90 90",
            "resolve  =", "kind     = address", "required = 0"])
        self.assertEqual(SigsFile.parse(sf.dumps())["brand_new"].group, "Zeta")


class SyntheticFileTests(unittest.TestCase):
    TEXT = ("\ufeff; preamble\r\n"
            "\r\n"
            "[a]\r\n"
            "group = G   ; comment\r\n"
            "  ; comment inside\r\n"
            "pattern=48 8B ; x\r\n"
            "custom_key = keep me\r\n"
            "kind = VALUE\r\n"
            "resolve = +1 u8\r\n"
            "\r\n"
            "[A]\r\n"
            "group = later wins\r\n"
            "required = maybe\r\n")

    def test_round_trip_crlf_bom_dupes(self):
        sf = SigsFile.parse(self.TEXT)
        self.assertEqual(sf.dumps(), self.TEXT)
        self.assertTrue(sf.bom)
        self.assertEqual(sf.newline, "\r\n")
        self.assertEqual(len(sf), 1)                       # [A] overrides [a]
        self.assertEqual(sf["a"].group, "later wins")
        self.assertTrue(any("duplicate" in w for w in sf.warnings))
        self.assertTrue(any("bad boolean" in p for p in sf["a"].problems))

    def test_extra_keys_and_comments_kept(self):
        text = self.TEXT.split("[A]")[0]
        sf = SigsFile.parse(text)
        e = sf["a"]
        self.assertEqual((e.group, e.pattern, e.kind, e.resolve), ("G", "48 8B", "value", "+1 u8"))
        self.assertEqual(e.extra, [("custom_key", "keep me")])
        e.resolve = "+0 i8"
        out = sf.dumps()
        self.assertIn("  ; comment inside\r\n", out)
        self.assertIn("custom_key = keep me\r\n", out)
        self.assertIn("resolve  = +0 i8\r\n", out)
        self.assertIn("group = G   ; comment\r\n", out)

    def test_create_and_rename(self):
        sf = SigsFile.create()
        sf.add(SigEntry("x", group="Core", pattern="90", resolve="+0"))
        sf.rename("x", "y")
        again = SigsFile.parse(sf.dumps())
        self.assertEqual(again.names(), ["y"])
        self.assertTrue(again.preamble[0].startswith("; Paradox signature file"))


if __name__ == "__main__":
    unittest.main()
