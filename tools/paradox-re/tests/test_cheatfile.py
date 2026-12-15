"""Tests of paradox_re.cheatfile (cheat files, docs/platform/CHEAT_FILE.md) and 'profiles new'.

Static only (no processes): address expressions, layout-preserving load/save, every validation
rule, agreement between docs/platform/cheatfile.schema.json and the Python structure check (with a
small JSON Schema evaluator below, so no jsonschema package is needed), the suggestion heuristics
and the 'cheats' commands against the test target's cheat file (tests/data/target) and target.exe
on disk. The live part ('cheats check -p' after the find wizard) is in test_e2e.py.
"""
import contextlib
import copy
import io
import json
import os
import re
import shutil
import unittest
import uuid

import helpers
from paradox_re import cheatfile as cf_mod
from paradox_re import cli
from paradox_re.cheatfile import (AddressError, CheatFile, CheatFileError, dumps, loads, parse_address, suggest,
                                  validate, validate_structure)
from paradox_re.sigsfile import SigsFile
from paradox_re.util import ParadoxError

DATA = os.path.join(helpers.TESTS_DIR, "data", "target")
TARGET_CHEATS = os.path.join(DATA, "trainer.json")
REPO = os.path.dirname(os.path.dirname(helpers.TOOL_ROOT))
SCHEMA_FILE = os.path.join(REPO, "docs", "platform", "cheatfile.schema.json")
WORK = os.path.join(helpers.WORK_DIR, "cheats", "run-%d-%s" % (os.getpid(), uuid.uuid4().hex[:6]))


def run_cli(*argv):
    """cli.main with the error handling of util.run_main: a ParadoxError is 'error: ...', exit 1."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = cli.main(list(argv))
        except ParadoxError as e:
            err.write("error: %s\n" % e)
            rc = 1
    return rc, out.getvalue(), err.getvalue()


def tearDownModule():
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        os.rmdir(os.path.dirname(WORK))
    except OSError:
        pass


# ====================================================================== mini JSON Schema evaluator
def _is_type(v, t):
    if t == "null":
        return v is None
    if t == "boolean":
        return isinstance(v, bool)
    if t == "object":
        return isinstance(v, dict)
    if t == "array":
        return isinstance(v, list)
    if t == "string":
        return isinstance(v, str)
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        return False
    if t == "number":
        return True
    if t == "integer":
        return isinstance(v, int) or float(v).is_integer()
    raise AssertionError("schema uses unknown type %r" % t)


def _json_eq(a, b):
    if isinstance(a, bool) or isinstance(b, bool):
        return type(a) is type(b) and a == b
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return a == b
    return type(a) is type(b) and a == b


def _ecma_search(pattern, s):
    # ECMA-262 '$' (without the m flag) matches only at the very end
    return re.search(pattern[:-1] + r"\Z" if pattern.endswith("$") else pattern, s) is not None


KNOWN = {"$schema", "$defs", "$ref", "title", "description", "type", "const", "enum", "pattern", "minLength",
         "minimum", "exclusiveMinimum", "properties", "patternProperties", "additionalProperties", "required",
         "propertyNames", "items", "minItems", "uniqueItems", "oneOf", "anyOf", "allOf"}


def schema_valid(schema, v, root=None):
    """Draft 2020-12 for the keywords the cheat file schema uses (anything else is an error)."""
    root = root if root is not None else schema
    if schema is True:
        return True
    if schema is False:
        return False
    unknown = set(schema) - KNOWN
    assert not unknown, "evaluator does not know %s" % unknown
    if "$ref" in schema:
        target = root
        for part in schema["$ref"][2:].split("/"):
            target = target[part]
        if not schema_valid(target, v, root):
            return False
    if "type" in schema:
        types = schema["type"] if isinstance(schema["type"], list) else [schema["type"]]
        if not any(_is_type(v, t) for t in types):
            return False
    if "const" in schema and not _json_eq(v, schema["const"]):
        return False
    if "enum" in schema and not any(_json_eq(v, e) for e in schema["enum"]):
        return False
    if isinstance(v, str):
        if len(v) < schema.get("minLength", 0):
            return False
        if "pattern" in schema and not _ecma_search(schema["pattern"], v):
            return False
    if _is_type(v, "number"):
        if "minimum" in schema and not v >= schema["minimum"]:
            return False
        if "exclusiveMinimum" in schema and not v > schema["exclusiveMinimum"]:
            return False
    if isinstance(v, dict):
        for k in schema.get("required", []):
            if k not in v:
                return False
        props = schema.get("properties", {})
        pats = schema.get("patternProperties", {})
        for k, item in v.items():
            if "propertyNames" in schema and not schema_valid(schema["propertyNames"], k, root):
                return False
            matched = False
            if k in props:
                matched = True
                if not schema_valid(props[k], item, root):
                    return False
            for p, sub in pats.items():
                if _ecma_search(p, k):
                    matched = True
                    if not schema_valid(sub, item, root):
                        return False
            if not matched and "additionalProperties" in schema:
                if not schema_valid(schema["additionalProperties"], item, root):
                    return False
    if isinstance(v, list):
        if len(v) < schema.get("minItems", 0):
            return False
        if "items" in schema and not all(schema_valid(schema["items"], x, root) for x in v):
            return False
        if schema.get("uniqueItems"):
            for i in range(len(v)):
                for j in range(i + 1, len(v)):
                    if _json_eq(v[i], v[j]):
                        return False
    if "allOf" in schema and not all(schema_valid(s, v, root) for s in schema["allOf"]):
        return False
    if "anyOf" in schema and not any(schema_valid(s, v, root) for s in schema["anyOf"]):
        return False
    if "oneOf" in schema and sum(1 for s in schema["oneOf"] if schema_valid(s, v, root)) != 1:
        return False
    return True


# ====================================================================== corpus
def base_doc():
    with open(TARGET_CHEATS, encoding="utf-8") as f:
        return loads(f.read())


def full_doc():
    """Every control/action combination, store ids and x_ keys at every level."""
    d = base_doc()
    d["x_top"] = {"anything": [1, 2]}
    d["game"]["steam_appid"] = 2093410
    d["game"]["epic_id"] = "abc123"
    d["game"]["gog_id"] = 1207658924
    d["game"]["builds"] = [{"label": "v1.0", "pe_timestamp": "0x6B09C8BC", "size_of_image": "0x24A1000",
                            "x_note": "first"}, {"pe_timestamp": "0x1", "size_of_image": "0x1000"}]
    d["trainer"]["plugin"] = "testplugin"
    d["trainer"]["multiplayer"] = "plugin"
    d["values"]["flags"] = {"type": "u8", "address": "[[[g_game] + game_off_world] + world_off_countries] + 0x9A"}
    d["values"]["god"] = {"type": "bool", "address": "target.exe + 0x100", "x_found": {"by": "hand"}}
    d["categories"].append({"id": "world", "name": "World", "x_icon": "star"})
    d["cheats"] += [
        {"id": "god", "name": "God mode", "category": "world", "control": "toggle", "action": "set", "value": "god",
         "on": 1, "off": 0, "hotkey": "Ctrl+F5", "description": "No damage.", "warning": "May break saves."},
        {"id": "flag_bit", "name": "Flag bit", "category": "world", "control": "toggle", "action": "bits",
         "value": "flags", "mask": 4, "requires": ["god"]},
        {"id": "no_reload", "name": "No reload", "category": "world", "control": "toggle", "action": "patch",
         "site": "g_game", "bytes": "90 90", "original": "74 05"},
        {"id": "speed", "name": "Treasury factor", "category": "world", "control": "slider", "action": "multiply",
         "value": "treasury", "min": 0.5, "max": 10, "step": 0.5},
        {"id": "pop_slider", "name": "Population", "category": "world", "control": "slider", "action": "set",
         "value": "population", "min": 0, "max": 100000, "step": 10, "x_ui": {"wide": True}},
        {"id": "set_gold", "name": "Gold 500", "category": "world", "control": "button", "action": "set",
         "value": "gold", "to": 500, "hotkey": "Shift+Num5"},
        {"id": "freeze_gold_100", "name": "Gold at 100", "category": "world", "control": "toggle", "action": "freeze",
         "value": "gold", "to": 100},
        {"id": "pick_flags", "name": "Flags", "category": "world", "control": "select", "action": "set",
         "value": "flags", "options": [{"name": "None", "value": 0}, {"name": "All", "value": 255, "x_c": 1}]},
        {"id": "sync", "name": "Sync", "category": "world", "control": "button", "action": "plugin",
         "plugin_command": "resync", "args": {"full": True}},
        {"id": "sync2", "name": "Sync toggle", "category": "world", "control": "toggle", "action": "plugin",
         "plugin_command": "resync"},
    ]
    return d


def mutate(fn):
    d = full_doc()
    fn(d)
    return d


def cheat(d, cid):
    return next(c for c in d["cheats"] if c["id"] == cid)


GOOD = {
    "target": base_doc,
    "full": full_doc,
    "minimal": lambda: cf_mod.new_document(game_id="g", name="G", process="g.exe"),
    "requires empty": lambda: mutate(lambda d: cheat(d, "god").__setitem__("requires", [])),
    "mask 1.0": lambda: mutate(lambda d: cheat(d, "flag_bit").__setitem__("mask", 1.0)),
    "plugin null": lambda: mutate(lambda d: d["trainer"].__setitem__("plugin", None)),
    "no optional game keys": lambda: mutate(lambda d: [d["game"].pop(k) for k in ("module", "builds", "steam_appid")]),
    "number as float text": lambda: mutate(lambda d: cheat(d, "treasury").__setitem__("max", loads("1e15"))),
}
BAD = {   # structural problems: the schema and validate_structure must both reject these
    "category not standard": lambda: mutate(lambda d: d["categories"].__setitem__(2, {"id": "misc", "name": "Misc"})),
    "category own name": lambda: mutate(lambda d: d["categories"][1].__setitem__("name", "Economy")),
    "category name of another": lambda: mutate(lambda d: d["categories"][0].__setitem__("name", "World")),
    "category name case": lambda: mutate(lambda d: d["categories"][0].__setitem__("name", "player")),
    "not an object": lambda: [1, 2],
    "missing format": lambda: mutate(lambda d: d.pop("format")),
    "format 2": lambda: mutate(lambda d: d.__setitem__("format", 2)),
    "format true": lambda: mutate(lambda d: d.__setitem__("format", True)),
    "format text": lambda: mutate(lambda d: d.__setitem__("format", "1")),
    "unknown top key": lambda: mutate(lambda d: d.__setitem__("cheat", [])),
    "missing cheats": lambda: mutate(lambda d: d.pop("cheats")),
    "game missing process": lambda: mutate(lambda d: d["game"].pop("process")),
    "process without exe": lambda: mutate(lambda d: d["game"].__setitem__("process", "game")),
    "process with path": lambda: mutate(lambda d: d["game"].__setitem__("process", "bin/game.exe")),
    "module txt": lambda: mutate(lambda d: d["game"].__setitem__("module", "game.txt")),
    "game id upper": lambda: mutate(lambda d: d["game"].__setitem__("id", "MyGame")),
    "game name unicode": lambda: mutate(lambda d: d["game"].__setitem__("name", "Caf\u00e9")),
    "game unknown key": lambda: mutate(lambda d: d["game"].__setitem__("steamid", 5)),
    "steam_appid text": lambda: mutate(lambda d: d["game"].__setitem__("steam_appid", "2093410")),
    "steam_appid zero": lambda: mutate(lambda d: d["game"].__setitem__("steam_appid", 0)),
    "epic_id empty": lambda: mutate(lambda d: d["game"].__setitem__("epic_id", "")),
    "builds object": lambda: mutate(lambda d: d["game"].__setitem__("builds", {})),
    "build bad timestamp": lambda: mutate(lambda d: d["game"]["builds"][0].__setitem__("pe_timestamp", "6B09C8BC")),
    "build too long": lambda: mutate(lambda d: d["game"]["builds"][0].__setitem__("size_of_image", "0x123456789")),
    "build missing size": lambda: mutate(lambda d: d["game"]["builds"][1].pop("size_of_image")),
    "version two parts": lambda: mutate(lambda d: d["trainer"].__setitem__("version", "1.0")),
    "author missing": lambda: mutate(lambda d: d["trainer"].pop("author")),
    "updated bad": lambda: mutate(lambda d: d["trainer"].__setitem__("updated", "2026-1-1")),
    "multiplayer online": lambda: mutate(lambda d: d["trainer"].__setitem__("multiplayer", "online")),
    "plugin empty": lambda: mutate(lambda d: d["trainer"].__setitem__("plugin", "")),
    "plugin with dll": lambda: mutate(lambda d: d["trainer"].__setitem__("plugin", "x.dll")),
    "signatures number": lambda: mutate(lambda d: d.__setitem__("signatures", 5)),
    "values list": lambda: mutate(lambda d: d.__setitem__("values", [])),
    "value bad type": lambda: mutate(lambda d: d["values"]["gold"].__setitem__("type", "int")),
    "value missing address": lambda: mutate(lambda d: d["values"]["gold"].pop("address")),
    "value empty address": lambda: mutate(lambda d: d["values"]["gold"].__setitem__("address", "")),
    "value extra key": lambda: mutate(lambda d: d["values"]["gold"].__setitem__("note", "x")),
    "value bad name": lambda: mutate(lambda d: d["values"].__setitem__("1gold", {"type": "i32", "address": "0"})),
    "value not object": lambda: mutate(lambda d: d["values"].__setitem__("x", "i32")),
    "category bad id": lambda: mutate(lambda d: d["categories"][0].__setitem__("id", "Economy")),
    "category missing name": lambda: mutate(lambda d: d["categories"][0].pop("name")),
    "cheat missing control": lambda: mutate(lambda d: cheat(d, "god").pop("control")),
    "cheat bad combo": lambda: mutate(lambda d: cheat(d, "treasury").__setitem__("action", "freeze")),
    "cheat bad control": lambda: mutate(lambda d: cheat(d, "sync").__setitem__("control", "knob")),
    "freeze without value": lambda: mutate(lambda d: cheat(d, "freeze_gold").pop("value")),
    "patch without original": lambda: mutate(lambda d: cheat(d, "no_reload").pop("original")),
    "patch bad bytes": lambda: mutate(lambda d: cheat(d, "no_reload").__setitem__("bytes", "9")),
    "step zero": lambda: mutate(lambda d: cheat(d, "treasury").__setitem__("step", 0)),
    "step text": lambda: mutate(lambda d: cheat(d, "treasury").__setitem__("step", "1")),
    "min bool": lambda: mutate(lambda d: cheat(d, "treasury").__setitem__("min", False)),
    "mask zero": lambda: mutate(lambda d: cheat(d, "flag_bit").__setitem__("mask", 0)),
    "mask fraction": lambda: mutate(lambda d: cheat(d, "flag_bit").__setitem__("mask", 1.5)),
    "options empty": lambda: mutate(lambda d: cheat(d, "pick_flags").__setitem__("options", [])),
    "option missing value": lambda: mutate(lambda d: cheat(d, "pick_flags")["options"][0].pop("value")),
    "option extra key": lambda: mutate(lambda d: cheat(d, "pick_flags")["options"][0].__setitem__("v", 1)),
    "requires text": lambda: mutate(lambda d: cheat(d, "flag_bit").__setitem__("requires", "god")),
    "requires twice": lambda: mutate(lambda d: cheat(d, "flag_bit").__setitem__("requires", ["god", "god"])),
    "hotkey F25": lambda: mutate(lambda d: cheat(d, "god").__setitem__("hotkey", "F25")),
    "hotkey lowercase": lambda: mutate(lambda d: cheat(d, "god").__setitem__("hotkey", "ctrl+F1")),
    "name trailing newline": lambda: mutate(lambda d: cheat(d, "god").__setitem__("name", "God\n")),
    "description empty": lambda: mutate(lambda d: cheat(d, "god").__setitem__("description", "")),
    "cheat unknown key": lambda: mutate(lambda d: cheat(d, "god").__setitem__("valu", "god")),
    "cheat extra combo key": lambda: mutate(lambda d: cheat(d, "god").__setitem__("amount", 1)),
    "plugin without command": lambda: mutate(lambda d: cheat(d, "sync").pop("plugin_command")),
    "cheat id digit": lambda: mutate(lambda d: cheat(d, "god").__setitem__("id", "1god")),
    "cheats item text": lambda: mutate(lambda d: d["cheats"].append("god")),
}


class SchemaAgreementTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(SCHEMA_FILE, encoding="utf-8") as f:
            cls.schema = json.load(f)

    def test_schema_file_is_current(self):
        with open(SCHEMA_FILE, encoding="utf-8") as f:
            self.assertEqual(f.read(), cf_mod.schema_text(),
                             "docs/platform/cheatfile.schema.json is stale: run 'paradox-re cheats schema -o ...'")

    def test_good_files(self):
        for name, make in GOOD.items():
            d = make()
            with self.subTest(name):
                self.assertEqual(validate_structure(d), [], name)
                self.assertTrue(schema_valid(self.schema, d), name)

    def test_bad_files(self):
        for name, make in BAD.items():
            d = make()
            with self.subTest(name):
                probs = validate_structure(d)
                self.assertTrue(probs, "%s: the Python check accepts it" % name)
                self.assertTrue(all(p.level == "error" for p in probs))
                self.assertFalse(schema_valid(self.schema, d), "%s: the schema accepts it" % name)

    def test_semantic_rules_are_not_structural(self):
        """Cross references are beyond the schema: valid there, errors in validate()."""
        d = mutate(lambda d: cheat(d, "god").__setitem__("category", "nope"))
        self.assertTrue(schema_valid(self.schema, d))
        self.assertEqual(validate_structure(d), [])
        self.assertTrue(any("category nope does not exist" in str(p) for p in validate(d)))

    def test_with_jsonschema_if_installed(self):
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed (optional)")
        v = jsonschema.Draft202012Validator(self.schema)
        for name, make in list(GOOD.items()) + list(BAD.items()):
            with self.subTest(name):
                self.assertEqual(v.is_valid(make()), name in GOOD, name)


# ====================================================================== rules
class ValidationTests(unittest.TestCase):
    def setUp(self):
        self.sigs = SigsFile.load(os.path.join(DATA, "sigs.ini"))

    def errors(self, doc, sigs=True):
        return [str(p) for p in validate(doc, self.sigs if sigs else None) if p.level == "error"]

    def assert_error(self, doc, *parts):
        errs = self.errors(doc)
        for part in parts:
            self.assertTrue(any(part in e for e in errs), "%r not in %s" % (part, errs))

    def test_target_file_is_clean(self):
        self.assertEqual([str(p) for p in validate(base_doc(), self.sigs)], [])

    def test_full_file_only_patch_site_kind(self):
        # g_game is a kind = address signature: fine as a patch site
        self.assertEqual(self.errors(full_doc()), [])

    def test_rules(self):
        A = "[[[g_game] + game_off_world] + world_off_countries]"
        cases = [
            (lambda d: d["cheats"].append(dict(cheat(d, "god"))), "cheat god: id is used twice"),
            (lambda d: d["categories"].append({"id": "world", "name": "World"}), "category world: id is used twice"),
            (lambda d: d["categories"].reverse(), "categories: must be in the standard order: player, money, items, units, world, game"),
            (lambda d: d["categories"].append({"id": "game", "name": "Game"}),
             "category game: no cheat uses it (list only the categories that have cheats)"),
            (lambda d: cheat(d, "god").__setitem__("category", "cars"), "category cars does not exist"),
            (lambda d: cheat(d, "freeze_gold").__setitem__("value", "golds"), "value golds does not exist"),
            (lambda d: cheat(d, "flag_bit").__setitem__("requires", ["nothing"]), "requires cheat nothing"),
            (lambda d: cheat(d, "flag_bit").__setitem__("requires", ["treasury"]), "which is not a toggle"),
            (lambda d: cheat(d, "god").__setitem__("requires", ["god"]), "cheat god: requires itself"),
            (lambda d: (cheat(d, "god").__setitem__("requires", ["flag_bit"])), "\"requires\" forms a cycle"),
            (lambda d: cheat(d, "treasury").update(min=10, max=5), "min 10 is greater than max 5"),
            (lambda d: cheat(d, "speed").update(min=10, max=5), "min 10 is greater than max 5"),
            (lambda d: cheat(d, "gold").__setitem__("max", 1e10), "max 10000000000 is out of range for i32"),
            (lambda d: cheat(d, "gold").__setitem__("step", 0.5), "step 0.5 has a fraction"),
            (lambda d: cheat(d, "set_gold").__setitem__("to", 2.5), "to 2.5 has a fraction"),
            (lambda d: cheat(d, "god").__setitem__("on", 2), "on 2 is out of range for bool"),
            (lambda d: cheat(d, "pick_flags")["options"][1].__setitem__("value", 256), "option 2 value 256"),
            (lambda d: cheat(d, "pick_flags")["options"][1].__setitem__("name", "None"), "used twice"),
            (lambda d: cheat(d, "flag_bit").__setitem__("mask", 0x100), "mask 0x100 does not fit in u8"),
            (lambda d: cheat(d, "flag_bit").__setitem__("value", "treasury"), "bits needs an integer value"),
            (lambda d: cheat(d, "add_gold_100").__setitem__("amount", 1.5), "amount 1.5 has a fraction"),
            (lambda d: cheat(d, "add_gold_100").__setitem__("value", "god"), "does not work on the bool value"),
            (lambda d: cheat(d, "set_gold").__setitem__("hotkey", "Ctrl+F5"), "also used by cheat god"),
            (lambda d: cheat(d, "set_gold").__setitem__("hotkey", "Ctrl+Ctrl+F6"), "repeats a modifier"),
            (lambda d: cheat(d, "no_reload").__setitem__("site", "game_off_world"), "needs kind = address"),
            (lambda d: cheat(d, "no_reload").__setitem__("site", "nowhere"), "site nowhere is not in the sigs.ini"),
            (lambda d: cheat(d, "no_reload").__setitem__("bytes", "90"), "same length"),
            (lambda d: d["trainer"].__setitem__("plugin", None), "action \"plugin\" needs trainer.plugin"),
            (lambda d: d["trainer"].__setitem__("plugin", None), "multiplayer \"plugin\" needs a \"plugin\" DLL"),
            (lambda d: d["values"]["gold"].__setitem__("address", A + " + ${gold}"), "refers to itself"),
            (lambda d: d["values"].update(a={"type": "i32", "address": "${b}"}, b={"type": "i32", "address": "${a}"}),
             "references form a cycle: a -> b -> a"),
            (lambda d: d["values"]["gold"].__setitem__("address", A + " + ${nothing}"), "there is no value nothing"),
            (lambda d: d["values"]["gold"].__setitem__("address", A + " + ${treasury}"), "${} needs an integer type"),
            (lambda d: d["values"]["gold"].__setitem__("address", A + " + no_such_sig"),
             "signature no_such_sig is not in the sigs.ini file"),
            (lambda d: d["values"]["gold"].__setitem__("address", A + " + "), "value gold: address: incomplete"),
            (lambda d: d["values"]["gold"].__setitem__("address", "[g_game"), "expected ']'"),
        ]
        for fn, part in cases:
            with self.subTest(part):
                self.assert_error(mutate(fn), part)

    def test_messages_are_one_line_ascii(self):
        d = mutate(lambda d: (cheat(d, "god").__setitem__("category", "cars"),
                              d["values"]["gold"].__setitem__("address", "${x}")))
        for p in validate(d, self.sigs):
            text = str(p)
            self.assertNotIn("\n", text)
            self.assertTrue(text.isascii())
            self.assertRegex(text, r"^(error|warning): ")

    def test_unused_category_is_an_error(self):
        d = mutate(lambda d: d["categories"].append({"id": "game", "name": "Game"}))
        probs = validate(d, self.sigs)
        self.assertEqual([p.level for p in probs], ["error"])
        self.assertIn("category game", str(probs[0]))
        self.assertIn("no cheat uses it", str(probs[0]))

    def test_standard_categories(self):
        self.assertEqual(cf_mod.STANDARD_CATEGORIES,
                         (("player", "Player"), ("money", "Money and resources"), ("items", "Items and equipment"),
                          ("units", "Units and vehicles"), ("world", "World"), ("game", "Game")))
        # every standard category, in order, is a valid file when each has a cheat
        d = full_doc()
        d["categories"] = [{"id": i, "name": n} for i, n in cf_mod.STANDARD_CATEGORIES]
        ids = [i for i, _n in cf_mod.STANDARD_CATEGORIES]
        for k, c in enumerate(d["cheats"]):
            c["category"] = ids[k % len(ids)]
        self.assertEqual(self.errors(d), [])
        # order: the same list with two neighbours swapped
        d["categories"][3], d["categories"][4] = d["categories"][4], d["categories"][3]
        self.assertEqual(self.errors(d), ["error: categories: must be in the standard order: player, money, items, units, world, game"])

    def test_generators_use_standard_categories(self):
        cf = CheatFile("x.json", base_doc())
        cf.doc["categories"] = []
        cf.doc["cheats"] = []
        for cid in ("game", "player", "units"):
            cf.ensure_category(cid)
        self.assertEqual(cf.doc["categories"], [{"id": "player", "name": "Player"}, {"id": "units", "name": "Units and vehicles"},
                                                {"id": "game", "name": "Game"}])
        with self.assertRaises(CheatFileError):
            cf.ensure_category("economy")
        cf.doc["cheats"].append({"id": "x", "name": "X", "category": "units", "control": "toggle", "action": "freeze", "value": "gold"})
        self.assertEqual(cf.drop_empty_categories(), ["player", "game"])
        self.assertEqual(cf.doc["categories"], [{"id": "units", "name": "Units and vehicles"}])
        for name, t, want in (("treasury", "f64", "money"), ("gold", "i32", "money"), ("health", "f32", "player"),
                              ("ammo", "u16", "items"), ("fuel", "f32", "money"), ("tank_count", "i32", "units"),
                              ("population", "i32", "world"), ("game_speed", "f32", "game"), ("god_mode", "bool", "game")):
            cid, cname = cf_mod.suggestion_category(name, t)
            self.assertEqual((name, cid), (name, want))
            self.assertEqual(cname, cf_mod.STANDARD_CATEGORY_NAMES[cid])
            self.assertTrue(all(c["category"] == cid for c in suggest(name, t)), name)


# ====================================================================== expressions
class FakeEnv:
    def __init__(self):
        self.mem = {0x1000: 0x2000, 0x2008: 0x3000}
        self.reads = []

    def sig(self, n):
        return {"g": 0x1000, "off": 8, "size": 56}[n]

    def module(self, n):
        return {"game.exe": 0x140000000, "my game.exe": 0x150000000, "a-b.dll": 0x7FF000000000}[n.lower()]

    def read_ptr(self, a):
        self.reads.append(a)
        if a not in self.mem:
            raise AddressError("cannot read %X" % a)
        return self.mem[a]

    def value(self, n):
        return {"idx": 2}[n]


class ExpressionTests(unittest.TestCase):
    def ev(self, text):
        return parse_address(text).evaluate(FakeEnv())

    def test_grammar(self):
        self.assertEqual(self.ev("16"), 16)                       # decimal
        self.assertEqual(self.ev("0x10"), 16)
        self.assertEqual(self.ev("2 + 3 * 4"), 14)                # precedence
        self.assertEqual(self.ev("(2 + 3) * 4"), 20)
        self.assertEqual(self.ev("10 - 2 - 3"), 5)                # left associative
        self.assertEqual(self.ev("-0x10 + 0x20"), 0x10)
        self.assertEqual(self.ev("[g]"), 0x2000)
        self.assertEqual(self.ev("[[g] + off]+${idx}*size+0x18"), 0x3000 + 2 * 56 + 0x18)
        self.assertEqual(self.ev("game.exe+0x10"), 0x140000010)
        self.assertEqual(self.ev("GAME.EXE"), 0x140000000)
        self.assertEqual(self.ev("a-b.dll-0x10"), 0x7FF000000000 - 0x10)
        self.assertEqual(self.ev("'My Game.exe' + 4"), 0x150000004)
        self.assertEqual(self.ev("0 - 1"), 0xFFFFFFFFFFFFFFFF)    # 64-bit wrap

    def test_names(self):
        e = parse_address("[[g_game] + game_off_world] + ${player_index} * country_size + game.exe")
        self.assertEqual(e.signatures, ["g_game", "game_off_world", "country_size"])
        self.assertEqual(e.refs, ["player_index"])
        self.assertEqual(e.modules, ["game.exe"])

    def test_errors(self):
        for bad in ("", "  ", "[g", "g]", "g +", "* 2", "0x", "0x1G", "12ab", "${", "${1x}", "$x", "g h",
                    "'nope'", "'x.exe", "()", "g # 1", "1..2"):
            with self.subTest(bad):
                with self.assertRaises(AddressError):
                    parse_address(bad)

    def test_unreadable_pointer(self):
        with self.assertRaises(AddressError):
            self.ev("[[g] + 0x100]")

    def test_value_order(self):
        order, cycles = cf_mod.value_order({"t": {"address": "${p} + 1"}, "p": {"address": "${q}"},
                                            "q": {"address": "5"}})
        self.assertEqual(order, ["q", "p", "t"])
        self.assertEqual(cycles, [])


# ====================================================================== file handling
class FileTests(unittest.TestCase):
    def setUp(self):
        self.dir = os.path.join(WORK, "file-" + uuid.uuid4().hex[:6])
        os.makedirs(self.dir)

    def test_round_trip_and_minimal_edit(self):
        with open(TARGET_CHEATS, encoding="utf-8") as f:
            text = f.read()
        cf = CheatFile.load(TARGET_CHEATS)
        self.assertEqual(cf.dumps(), text)                          # byte for byte
        self.assertEqual(dumps(cf.doc) + "\n", json.dumps(json.loads(text), indent=2) + "\n")
        path = os.path.join(self.dir, "trainer.json")
        cf.save(path)
        cf2 = CheatFile.load(path)
        cf2.set_value("ammo", "u16", "[[[g_session] + session_off_player] + player_off_inventory] + 0x18")
        cf2.save()
        with open(path, encoding="utf-8") as f:
            new = f.read()
        self.assertTrue(new.endswith("}\n"))
        old_lines, new_lines = text.splitlines(), new.splitlines()
        added = [l for l in new_lines if l not in old_lines]
        self.assertEqual(len(new_lines) - len(old_lines), 4, added)    # the new value only, plus a comma
        self.assertEqual(list(cf2.doc), list(cf.doc))                   # key order kept
        self.assertIn("x_note", cf2.doc)

    def test_number_text_and_unknown_keys_kept(self):
        text = ('{\n  "format": 1,\n  "x_a": {\n    "deep": [\n      1.50,\n      1e15\n    ]\n  },\n'
                '  "values": {}\n}\n')
        doc = loads(text)
        self.assertEqual(dumps(doc) + "\n", text)
        doc["values"]["v"] = {"type": "f32", "address": "1", "x_b": True}
        out = dumps(doc)
        self.assertIn("1.50", out)
        self.assertIn("1e15", out)
        self.assertIn('"x_b": true', out)

    def test_duplicate_keys_and_bad_json(self):
        with self.assertRaises(CheatFileError) as cm:
            loads('{"a": 1, "a": 2}')
        self.assertIn('duplicate key "a"', str(cm.exception))
        with self.assertRaises(CheatFileError) as cm:
            loads('{"a": 1,}')
        self.assertIn("line 1", str(cm.exception))
        with self.assertRaises(CheatFileError):
            loads('{"a": NaN}')

    def test_set_value_replace_keeps_x_keys(self):
        cf = CheatFile(os.path.join(self.dir, "t.json"), base_doc())
        cf.values["gold"]["x_mine"] = 1
        with self.assertRaises(CheatFileError):
            cf.set_value("gold", "i32", "0x10")
        self.assertEqual(cf.set_value("gold", "i32", cf.values["gold"]["address"]), "unchanged")
        self.assertEqual(cf.set_value("gold", "u32", "0x10", replace=True), "replaced")
        self.assertEqual(cf.values["gold"], {"type": "u32", "address": "0x10", "x_mine": 1})
        with self.assertRaises(AddressError):
            cf.set_value("bad", "i32", "[")


# ====================================================================== suggestions
class SuggestTests(unittest.TestCase):
    def kinds(self, name, t, **kw):
        return [(c["control"], c["action"]) for c in suggest(name, t, **kw)]

    def test_heuristics(self):
        self.assertEqual(self.kinds("treasury", "f64"), [("number", "set"), ("toggle", "freeze"),
                                                         ("button", "add"), ("button", "add")])
        for n in ("gold", "player_cash", "Credits", "moneyTotal"):
            self.assertEqual(cf_mod.classify(n, "i32"), "money", n)
        self.assertEqual(self.kinds("health", "f32"), [("toggle", "freeze"), ("number", "set")])
        self.assertEqual(suggest("shield", "i32")[0]["name"], "Infinite shield")
        self.assertEqual(self.kinds("ammo", "u16"), [("toggle", "freeze")])
        self.assertEqual(suggest("grenades", "i32")[0]["id"], "infinite_grenades")
        self.assertEqual(self.kinds("population", "i32"), [("number", "set"), ("toggle", "freeze")])
        self.assertEqual(self.kinds("game_speed", "f32"), [("slider", "set")])
        self.assertEqual(self.kinds("damage_multiplier", "f64"), [("slider", "set")])
        g = suggest("god_mode", "bool")
        self.assertEqual((g[0]["control"], g[0]["action"], g[0]["on"], g[0]["off"]), ("toggle", "set", 1, 0))

    def test_amounts_follow_the_magnitude(self):
        amounts = [c["amount"] for c in suggest("treasury", "f64", current=12345.5) if c["action"] == "add"]
        self.assertEqual(amounts, [10000, 100000])
        amounts = [c["amount"] for c in suggest("gold", "i32", current=777) if c["action"] == "add"]
        self.assertEqual(amounts, [100, 1000])
        amounts = [c["amount"] for c in suggest("coins", "u8", current=50) if c["action"] == "add"]
        self.assertEqual(amounts, [10, 100])
        self.assertEqual([c["amount"] for c in suggest("coins", "i8", current=50) if c["action"] == "add"], [10, 100])
        self.assertEqual(suggest("gold", "i8")[0]["max"], 127)

    def test_suggestions_validate(self):
        sigs = SigsFile.load(os.path.join(DATA, "sigs.ini"))
        for name, t, cur in (("treasury", "f64", 12345.5), ("gold", "i32", 777), ("health", "f32", 87.5),
                             ("ammo", "u16", 321), ("score", "i64", 9000000001), ("speed", "f32", 1.0),
                             ("flag", "bool", 1), ("morale", "i8", -5), ("ammo2", "u8", None)):
            cf = CheatFile("x.json", base_doc())
            cf.doc["values"][name] = {"type": t, "address": "[g_game] + 0x10"}
            cf.doc["cheats"] = []
            cf.doc["categories"] = []
            added, skipped = cf_mod.apply_suggestions(cf, suggest(name, t, current=cur))
            self.assertTrue(added)
            errs = [str(p) for p in validate(cf.doc, sigs) if p.level == "error"]
            self.assertEqual(errs, [], "%s %s" % (name, t))


# ====================================================================== command line
class CliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        helpers.build_target()

    def setUp(self):
        self.dir = os.path.join(WORK, "cli-" + uuid.uuid4().hex[:6])
        os.makedirs(self.dir)
        shutil.copyfile(os.path.join(DATA, "sigs.ini"), os.path.join(self.dir, "sigs.ini"))
        self.file = os.path.join(self.dir, "trainer.json")

    def ok(self, *argv):
        rc, out, err = run_cli(*argv)
        self.assertEqual(rc, 0, out + err)
        return out

    def test_workflow(self):
        out = self.ok("cheats", "init", "-p", "target.exe", "--exe", helpers.TARGET_EXE, "--sigs",
                      os.path.join(self.dir, "sigs.ini"), "--name", "Test target", "--steam-appid", "480")
        self.assertIn("created", out)
        doc = CheatFile.load(self.file).doc
        self.assertEqual(list(doc), ["format", "game", "trainer", "signatures", "values", "categories", "cheats"])
        self.assertEqual(doc["game"]["id"], "target")
        self.assertEqual(doc["game"]["steam_appid"], 480)
        self.assertEqual(doc["signatures"], "sigs.ini")
        self.assertEqual(doc["trainer"]["author"], "thefarawaydev")
        self.assertEqual(doc["trainer"]["multiplayer"], "blocked")
        self.assertEqual(doc["trainer"]["version"], "0.1.0")
        b = doc["game"]["builds"][0]
        from paradox_re.pe import PEImage
        img = PEImage.from_file(helpers.TARGET_EXE)
        self.assertEqual((int(b["pe_timestamp"], 16), int(b["size_of_image"], 16)), (img.timestamp, img.size_of_image))
        rc, _o, err = run_cli("cheats", "init", "-p", "target.exe", "--sigs", os.path.join(self.dir, "sigs.ini"))
        self.assertEqual(rc, 1)                                          # exists
        A = "[[[g_session] + session_off_player] + player_off_inventory]"
        self.ok("cheats", "add-value", "gold", "-t", "i32", "--address", A + " + inventory_off_gold", "-f", self.file)
        self.ok("cheats", "add-value", "ammo", "-t", "u16", "-a", A + " + 0x18", "-f", self.file)
        rc, out, err = run_cli("cheats", "add-value", "x", "-t", "i32", "-a", "[nope] + 1", "-f", self.file)
        self.assertEqual(rc, 1)
        self.assertIn("nope", err)
        out = self.ok("cheats", "add", "Freeze gold", "-c", "money", "--control", "toggle", "--action", "freeze",
                      "--value", "gold", "--hotkey", "F1", "-f", self.file)
        self.assertIn("added category money (Money and resources)", out)
        self.ok("cheats", "add", "add_gold", "-c", "money", "--control", "button", "--action", "add",
                "--value", "gold", "--amount", "1000", "--hotkey", "F2", "-f", self.file)
        # a category that sorts before the existing one goes in front of it
        self.ok("cheats", "add", "ammo_mode", "-c", "player", "--control", "select",
                "--action", "set", "--value", "ammo", "--option", "Empty=0", "--option", "Full=999", "-f", self.file)
        self.assertEqual(CheatFile.load(self.file).doc["categories"],
                         [{"id": "player", "name": "Player"}, {"id": "money", "name": "Money and resources"}])
        # only the standard categories can be used
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
            run_cli("cheats", "add", "z", "-c", "economy", "--control", "toggle", "--action", "freeze",
                    "--value", "gold", "-f", self.file)
        # refused: duplicate hotkey (a new error), missing --value, wrong key for the combination
        for argv, part in ((("dup", "-c", "money", "--control", "toggle", "--action", "freeze", "--value", "gold",
                             "--hotkey", "F1"), "also used by cheat freeze_gold"),
                           (("nov", "-c", "money", "--control", "toggle", "--action", "freeze"), "needs --value"),
                           (("x", "-c", "money", "--control", "toggle", "--action", "freeze", "--value", "gold",
                             "--amount", "5"), "does not take --amount"),
                           (("y", "-c", "money", "--control", "number", "--action", "add", "--value", "gold"),
                            "cannot use action add")):
            rc, out, err = run_cli("cheats", "add", *argv, "-f", self.file)
            self.assertEqual(rc, 1, out + err)
            self.assertIn(part, out + err)
        out = self.ok("cheats", "suggest", "gold", "--around", "777", "--apply", "-f", self.file)
        self.assertIn("exists", out)                                    # freeze_gold was there already
        doc = CheatFile.load(self.file).doc
        ids = [c["id"] for c in doc["cheats"]]
        self.assertEqual(ids, ["freeze_gold", "add_gold", "ammo_mode", "gold", "add_gold_100", "add_gold_1000"])
        out = self.ok("cheats", "list", "-f", self.file)
        self.assertIn("freeze_gold", out)
        self.assertIn("2 values, 2 categories, 6 cheats", out)
        self.assertTrue(out.isascii())
        out = self.ok("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertIn("0 errors", out)
        self.assertIn("inventory_off_gold", out)
        # removing a value that cheats use is refused; removing cheats works
        rc, out, err = run_cli("cheats", "remove", "--value", "ammo", "-f", self.file)
        self.assertEqual(rc, 1)
        self.assertIn("cheat ammo_mode", err)
        out = self.ok("cheats", "remove", "ammo_mode", "-f", self.file)
        self.assertIn("player", out)                                    # its category is empty now and goes too
        self.assertEqual([c["id"] for c in CheatFile.load(self.file).doc["categories"]], ["money"])
        self.ok("cheats", "remove", "--value", "ammo", "-f", self.file)
        self.assertNotIn("ammo", CheatFile.load(self.file).values)

    def test_check_shipped_target_file(self):
        out = self.ok("cheats", "check", "-f", TARGET_CHEATS, "--exe", helpers.TARGET_EXE)
        self.assertIn("5 values, 9 cheats: 0 errors", out)
        for name in ("g_game", "game_off_player", "country_size", "inventory_off_score"):
            self.assertRegex(out, r"(?m)^%s\s+\w+\s+Ok\s" % name)

    def test_check_reports_errors(self):
        doc = base_doc()
        doc["cheats"][0]["category"] = "nope"
        doc["values"]["gold"]["address"] = "[[g_session] + missing_sig] + 4"
        doc["values"]["gold"]["type"] = "int"
        with open(self.file, "w", encoding="ascii") as f:
            f.write(dumps(doc) + "\n")
        rc, out, err = run_cli("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 1)
        errs = [l for l in out.splitlines() if l.startswith("error: ")]
        self.assertTrue(any("value gold" in e and '"type" must be one of' in e for e in errs), out)
        self.assertTrue(any("cheat treasury" in e and "category nope" in e for e in errs), out)
        self.assertTrue(any("signature missing_sig is not in the sigs.ini" in e for e in errs), out)
        # a broken signature is reported against the exe on disk
        doc = base_doc()
        with open(self.file, "w", encoding="ascii") as f:
            f.write(dumps(doc) + "\n")
        sf = SigsFile.load(os.path.join(self.dir, "sigs.ini"))
        sf["country_size"].pattern = "DE AD BE EF 01"
        sf.save()
        rc, out, err = run_cli("cheats", "check", "-f", self.file, "--exe", helpers.TARGET_EXE)
        self.assertEqual(rc, 1)
        self.assertIn("error: signature country_size: Not found against target.exe", out)
        # invalid JSON: one line, exit 1
        with open(self.file, "w", encoding="ascii") as f:
            f.write('{"format": 1,,}')
        rc, out, err = run_cli("cheats", "check", "-f", self.file)
        self.assertEqual(rc, 1)
        self.assertIn("not valid JSON", err)

    def test_profiles_new(self):
        toml = os.path.join(self.dir, "newgame.toml")
        sigs = os.path.join(self.dir, "newgame", "sigs.ini")
        out = self.ok("profiles", "new", "newgame", "--process", "NewGame.exe", "--exe", helpers.TARGET_EXE,
                      "--sigs", sigs, "-o", toml)
        self.assertIn("created", out)
        from paradox_re import profiles
        p = profiles.load_profile(toml)
        self.assertEqual((p.name, p.process, p.module), ("newgame", "NewGame.exe", "NewGame.exe"))
        self.assertEqual(os.path.normcase(p.sigs), os.path.normcase(sigs))
        cheats = os.path.join(self.dir, "newgame", "trainer.json")
        self.assertEqual(os.path.normcase(p.cheats), os.path.normcase(cheats))
        self.assertEqual(len(SigsFile.load(sigs)), 0)
        with open(sigs, encoding="ascii") as f:
            self.assertTrue(f.readline().startswith("; Signatures of New game (NewGame.exe)"))
        doc = CheatFile.load(cheats).doc
        self.assertEqual((doc["game"]["id"], doc["game"]["process"], doc["signatures"]),
                         ("newgame", "NewGame.exe", "sigs.ini"))
        self.assertEqual(len(doc["game"]["builds"]), 1)
        # the profile drives the cheats commands
        out = self.ok("cheats", "list", "--profile", toml)
        self.assertIn("0 values", out)
        rc, out, err = run_cli("profiles", "new", "newgame", "--process", "NewGame.exe", "--sigs", sigs, "-o", toml)
        self.assertEqual(rc, 1)                                           # exists
        rc, out, err = run_cli("profiles", "new", "Bad Name", "--process", "x.exe", "-o", toml + "2")
        self.assertEqual(rc, 1)

    def test_help_texts(self):
        for argv in (["cheats"], ["cheats", "init"], ["cheats", "add"], ["cheats", "add-value"], ["cheats", "check"],
                     ["cheats", "suggest"], ["cheats", "remove"], ["cheats", "list"], ["profiles"],
                     ["access"], ["scan", "first"], ["find"]):
            out = io.StringIO()
            with contextlib.redirect_stdout(out), self.assertRaises(SystemExit):
                cli.main(argv + ["--help"])
            self.assertTrue(out.getvalue().isascii(), argv)
            self.assertIn("usage:", out.getvalue())


if __name__ == "__main__":
    unittest.main()
