"""Tests for build_catalog.py (stdlib unittest).

    python -m unittest discover -s tools/catalog -p "test_*.py"

Each test builds a small repository tree in a temporary folder; one test checks that the committed
games/catalog.json is current.
"""

import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

import build_catalog as bc

REPO = Path(__file__).resolve().parent.parent.parent


def trainer_doc(gid="demo-game", name="Demo Game", **extra):
    doc = {
        "format": 1,
        "game": {"id": gid, "name": name, "process": "demo.exe", "steam_appid": 480, "builds": []},
        "trainer": {"version": "1.2.3", "author": "someone", "updated": "2026-01-02", "multiplayer": "local", "plugin": None},
        "signatures": "sigs.ini",
        "values": {},
        "categories": [{"id": "a", "name": "A"}, {"id": "b", "name": "B"}],
        "cheats": [
            {"id": "one", "name": "First cheat", "category": "a", "control": "button", "action": "plugin", "plugin_command": "x"},
            {"id": "two", "name": "Second cheat", "category": "b", "control": "button", "action": "plugin", "plugin_command": "y"},
        ],
    }
    doc.update(extra)
    return doc


class TreeCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        (self.root / "games").mkdir()

    def tearDown(self):
        self._tmp.cleanup()

    def add_trainer(self, doc, folder=None):
        d = self.root / "games" / (folder or doc["game"]["id"])
        d.mkdir(parents=True, exist_ok=True)
        (d / "trainer.json").write_text(json.dumps(doc), encoding="utf-8")

    def add_extra(self, games):
        (self.root / "games" / "catalog_extra.json").write_text(json.dumps({"format": 1, "games": games}), encoding="utf-8")

    def run_main(self, *args):
        err = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
            rc = bc.main(["--root", str(self.root), *args])
        return rc, err.getvalue()


class BuildTests(TreeCase):
    def test_entry_from_trainer(self):
        self.add_trainer(trainer_doc(x_catalog={"summary": "A demo."}))
        cat = bc.build(self.root)
        self.assertEqual(cat["format"], 1)
        self.assertEqual(cat["updated"], "2026-01-02")
        self.assertEqual(len(cat["games"]), 1)
        g = cat["games"][0]
        self.assertEqual(list(g), ["id", "name", "process", "stores", "trainer", "path", "status", "hidden", "summary", "cheat_names"])
        self.assertEqual(g["id"], "demo-game")
        self.assertEqual(g["stores"], {"steam": 480, "epic": None, "gog": None})
        self.assertEqual(g["trainer"], {"version": "1.2.3", "updated": "2026-01-02", "author": "someone",
                                        "cheats": 2, "categories": 2, "multiplayer": "local"})
        self.assertEqual(g["path"], "games/demo-game/trainer.json")
        self.assertEqual(g["cheat_names"], ["First cheat", "Second cheat"])
        # Without status and hidden in x_catalog a trainer is ready and visible.
        self.assertEqual(g["status"], "ready")
        self.assertFalse(g["hidden"])

    def test_x_catalog_fields(self):
        doc = trainer_doc(x_catalog={"status": "beta", "hidden": True, "summary": "A demo.",
                                     "stores": {"epic": "Fern", "steam": None}})
        self.add_trainer(doc)
        g = bc.build(self.root)["games"][0]
        self.assertEqual(g["status"], "beta")
        self.assertTrue(g["hidden"])
        self.assertEqual(g["summary"], "A demo.")
        self.assertEqual(g["stores"], {"steam": None, "epic": "Fern", "gog": None})

    def test_extra_plugin_entry(self):
        base = {"id": "alpha", "name": "Alpha", "process": "Alpha.exe",
                "trainer": {"version": "2.0.0", "updated": "2026-05-06", "author": "me", "multiplayer": "plugin"},
                "status": "ready", "summary": "In the game.", "cheat_names": ["A"]}
        self.add_extra([dict(base, plugin={"file": "games\\alpha\\Alpha.dll"})])
        g = bc.build(self.root)["games"][0]
        self.assertEqual(g["plugin"], {"file": "games/alpha/Alpha.dll", "menu_key": "Insert"})   # forward slashes, default key
        self.assertEqual(list(g)[-1], "plugin")
        self.add_extra([dict(base)])
        self.assertNotIn("plugin", bc.build(self.root)["games"][0])                              # only in-game trainers have it
        for bad in ({"file": ""}, {"file": "../x.dll"}, {"file": "C:/x.dll"}, {"file": "a.dll", "key": "F1"}, {"file": "a.dll", "menu_key": ""}):
            self.add_extra([dict(base, plugin=bad)])
            with self.assertRaises(bc.CatalogError):
                bc.build(self.root)

    def test_extra_entries_and_sorting(self):
        self.add_trainer(trainer_doc(gid="zeta", name="Zeta", x_catalog={"summary": "Z."}))
        self.add_extra([{
            "id": "alpha", "name": "alpha game", "process": "Alpha.exe", "stores": {"steam": 7},
            "trainer": {"version": "2.0.0", "updated": "2026-05-06", "author": "me", "multiplayer": "plugin"},
            "status": "legacy", "summary": "Old one.", "cheat_names": ["A", "B", "C"],
        }])
        cat = bc.build(self.root)
        self.assertEqual([g["id"] for g in cat["games"]], ["alpha", "zeta"])   # by name, case-insensitive
        self.assertEqual(cat["updated"], "2026-05-06")                          # newest trainer date
        a = cat["games"][0]
        self.assertIsNone(a["path"])
        self.assertFalse(a["hidden"])
        self.assertEqual(a["trainer"]["cheats"], 3)
        self.assertEqual(a["trainer"]["categories"], 0)
        self.assertEqual(a["stores"], {"steam": 7, "epic": None, "gog": None})

    def test_errors(self):
        cases = [
            (trainer_doc(x_catalog={"summary": "x", "status": "done"}), "status must be one of"),
            (trainer_doc(x_catalog={"summary": "x", "colour": 1}), "unknown key"),
            (trainer_doc(), "summary is required"),
            (trainer_doc(x_catalog={"summary": "café"}), "plain printable ASCII"),
            (trainer_doc(x_catalog={"summary": "x", "stores": {"steam": -1}}), "positive integer"),
            (trainer_doc(x_catalog={"summary": "x", "stores": {"origin": 1}}), "unknown store"),
        ]
        for doc, message in cases:
            with self.subTest(message=message):
                self.add_trainer(doc)
                with self.assertRaises(bc.CatalogError) as ctx:
                    bc.build(self.root)
                self.assertIn(message, str(ctx.exception))

    def test_folder_must_match_id(self):
        self.add_trainer(trainer_doc(x_catalog={"summary": "x"}), folder="other")
        with self.assertRaisesRegex(bc.CatalogError, "folder name"):
            bc.build(self.root)

    def test_duplicate_id(self):
        self.add_trainer(trainer_doc(x_catalog={"summary": "x"}))
        self.add_extra([{"id": "demo-game", "name": "Again", "process": "a.exe",
                         "trainer": {"version": "1.0.0", "updated": "2026-01-01", "author": "a"},
                         "status": "planned", "summary": "Dup.", "cheat_names": []}])
        with self.assertRaisesRegex(bc.CatalogError, "listed twice"):
            bc.build(self.root)


class CheckModeTests(TreeCase):
    def test_write_then_check(self):
        self.add_trainer(trainer_doc(x_catalog={"summary": "x"}))
        rc, _ = self.run_main("--check")
        self.assertEqual(rc, 1)                      # missing
        self.assertEqual(self.run_main()[0], 0)      # write
        out = self.root / "games" / "catalog.json"
        raw = out.read_bytes()
        self.assertNotIn(b"\r\n", raw)
        self.assertTrue(raw.endswith(b"\n"))
        self.assertEqual(self.run_main("--check")[0], 0)
        # CRLF checkouts (git autocrlf) still count as current.
        out.write_bytes(raw.replace(b"\n", b"\r\n"))
        self.assertEqual(self.run_main("--check")[0], 0)
        # A changed trainer makes the committed catalog stale.
        self.add_trainer(trainer_doc(x_catalog={"summary": "changed"}))
        rc, err = self.run_main("--check")
        self.assertEqual(rc, 1)
        self.assertIn("stale", err)

    def test_bad_source_is_exit_2(self):
        self.add_trainer(trainer_doc())
        rc, err = self.run_main()
        self.assertEqual(rc, 2)
        self.assertIn("summary is required", err)


class RepositoryTests(unittest.TestCase):
    def test_committed_catalog_is_current(self):
        expected = bc.render(bc.build(REPO))
        current = (REPO / "games" / "catalog.json").read_text(encoding="utf-8").replace("\r\n", "\n")
        self.assertEqual(current, expected, "games/catalog.json is stale: run python tools/catalog/build_catalog.py")

    def test_repository_entries(self):
        games = {g["id"]: g for g in bc.build(REPO)["games"]}
        self.assertTrue(games["test-target"]["hidden"])
        sr = games["supremeruler2030"]
        self.assertEqual(sr["status"], "ready")   # an in-game trainer the app loads itself
        self.assertEqual(sr["plugin"], {"file": "games/supremeruler2030/Paradox.dll", "menu_key": "Insert"})
        self.assertIsNone(sr["path"])
        self.assertEqual(sr["stores"]["steam"], 2093410)
        self.assertEqual(sr["process"], "SupremeRuler2030.exe")
        self.assertEqual(sr["trainer"]["version"], "1.1.0")
        self.assertEqual(sr["trainer"]["multiplayer"], "plugin")
        self.assertFalse(sr["hidden"])
        self.assertGreater(len(sr["cheat_names"]), 10)

    def test_helper_toggles_are_kept_on(self):
        # A helper ends a toggle 1.5 seconds after the last write. Only "freeze" keeps writing; "set" writes once.
        for path in sorted((REPO / "games").glob("*/trainer.json")):
            data = json.loads(path.read_text(encoding="utf-8"))
            if not data["trainer"].get("plugin"):
                continue
            helper = "[" + data["trainer"]["plugin"] + ".dll+0x28]"
            for c in data["cheats"]:
                if c["control"] != "toggle" or helper not in data["values"].get(c.get("value"), {}).get("address", ""):
                    continue
                with self.subTest(game=path.parent.name, cheat=c["id"]):
                    self.assertEqual((c["action"], c.get("to")), ("freeze", 1))


if __name__ == "__main__":
    unittest.main()
