"""Regenerates engine/tests/data/cheatfile_cases.json: the expected problems of every case are
computed by Paradox RE's validate() (tools/paradox-re/paradox_re/cheatfile.py), so the C++ validator
is held to the same output. Run from anywhere:  python engine/tests/gen_cheatfile_cases.py
"""
import copy, json, os, sys
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, "tools", "paradox-re"))
from paradox_re.cheatfile import validate, loads
from paradox_re.sigsfile import SigsFile

DATA = os.path.join(REPO, "tools", "paradox-re", "tests", "data", "target")
with open(os.path.join(DATA, "trainer.json"), encoding="utf-8") as f:
    base = json.load(f)
base["signatures"] = "../../../tools/paradox-re/tests/data/target/sigs.ini"
base["x_top"] = {"anything": [1, 2]}
base["game"]["steam_appid"] = 2093410
base["game"]["epic_id"] = "abc123"
base["game"]["gog_id"] = 1207658924
base["game"]["builds"] = [{"label": "v1.0", "pe_timestamp": "0x6B09C8BC", "size_of_image": "0x24A1000", "x_note": "first"},
                          {"pe_timestamp": "0x1", "size_of_image": "0x1000"}]
base["trainer"]["plugin"] = "testplugin"
base["trainer"]["multiplayer"] = "plugin"
base["values"]["flags"] = {"type": "u8", "address": "[[[g_game] + game_off_world] + world_off_countries] + 0x9A"}
base["values"]["god"] = {"type": "bool", "address": "target.exe + 0x100", "x_found": {"by": "hand"}}
base["categories"].append({"id": "world", "name": "World", "x_icon": "star"})
base["cheats"] += [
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

A = "[[[g_game] + game_off_world] + world_off_countries]"
# a kind = capture entry: name, pattern, resolve, register, steal, extra line
CAP = "[%s]\npattern  = %s\nresolve  = %s\nkind     = capture\nrequired = 0\nregister = %s\nsteal    = %s\n%s\n"
def S(path, value): return {"op": "set", "path": path, "value": value}
def R(path): return {"op": "remove", "path": path}
def P(path, value): return {"op": "append", "path": path, "value": value}
def RAW(path, text): return {"op": "set_raw", "path": path, "text": text}   # number literal kept as text

cases = [
    ("base is clean", []),
    ("not an object", [{"op": "replace_doc", "value": [1, 2]}]),
    ("missing format", [R(["format"])]),
    ("format 2", [S(["format"], 2)]),
    ("format 1.0", [RAW(["format"], "1.0")]),
    ("format true", [S(["format"], True)]),
    ("format text", [S(["format"], "1")]),
    ("unknown top key", [S(["cheat"], [])]),
    ("missing cheats", [R(["cheats"])]),
    ("game not object", [S(["game"], None)]),
    ("game missing process", [R(["game", "process"])]),
    ("process without exe", [S(["game", "process"], "game")]),
    ("process with path", [S(["game", "process"], "bin/game.exe")]),
    ("module txt", [S(["game", "module"], "game.txt")]),
    ("module dll", [S(["game", "module"], "Game-Win64.DLL")]),
    ("game id upper", [S(["game", "id"], "MyGame")]),
    ("game name unicode", [S(["game", "name"], "Caf\u00e9")]),
    ("game unknown key", [S(["game", "steamid"], 5)]),
    ("steam_appid text", [S(["game", "steam_appid"], "2093410")]),
    ("steam_appid zero", [S(["game", "steam_appid"], 0)]),
    ("gog_id float", [RAW(["game", "gog_id"], "5.0")]),
    ("epic_id empty", [S(["game", "epic_id"], "")]),
    ("builds object", [S(["game", "builds"], {})]),
    ("build not object", [P(["game", "builds"], "0x1")]),
    ("build bad timestamp", [S(["game", "builds", 0, "pe_timestamp"], "6B09C8BC")]),
    ("build too long", [S(["game", "builds", 0, "size_of_image"], "0x123456789")]),
    ("build missing size", [R(["game", "builds", 1, "size_of_image"])]),
    ("version two parts", [S(["trainer", "version"], "1.0")]),
    ("author missing", [R(["trainer", "author"])]),
    ("updated bad", [S(["trainer", "updated"], "2026-1-1")]),
    ("multiplayer online", [S(["trainer", "multiplayer"], "online")]),
    ("plugin empty", [S(["trainer", "plugin"], "")]),
    ("plugin with dll", [S(["trainer", "plugin"], "x.dll")]),
    ("plugin null", [S(["trainer", "plugin"], None)]),
    ("signatures number", [S(["signatures"], 5)]),
    ("values list", [S(["values"], [])]),
    ("value bad type", [S(["values", "gold", "type"], "int")]),
    ("value missing address", [R(["values", "gold", "address"])]),
    ("value empty address", [S(["values", "gold", "address"], "")]),
    ("value extra key", [S(["values", "gold", "note"], "x")]),
    ("value bad name", [S(["values", "1gold"], {"type": "i32", "address": "0"})]),
    ("value not object", [S(["values", "x"], "i32")]),
    ("categories not list", [S(["categories"], {})]),
    ("category bad id", [S(["categories", 0, "id"], "Economy")]),
    ("category missing name", [R(["categories", 0, "name"])]),
    ("category not object", [P(["categories"], 5)]),
    ("cheat missing control", [R(["cheats", "id=god", "control"])]),
    ("cheat bad combo", [S(["cheats", "id=treasury", "action"], "freeze")]),
    ("cheat bad control", [S(["cheats", "id=sync", "control"], "knob")]),
    ("freeze without value", [R(["cheats", "id=freeze_gold", "value"])]),
    ("patch without original", [R(["cheats", "id=no_reload", "original"])]),
    ("patch bad bytes", [S(["cheats", "id=no_reload", "bytes"], "9")]),
    # patches with a code cave
    ("cave patch", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("cave patch with slot value", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7"),
                                    S(["values", "me"], {"type": "u64", "address": "target.exe + 0x200"}), S(["cheats", "id=no_reload", "value"], "me")]),
    ("cave patch with bytes too", [S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("cave patch without bytes or cave", [R(["cheats", "id=no_reload", "bytes"])]),
    ("cave patch short original", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("cave patch long original", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], " ".join(["90"] * 33)), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("cave patch bad text", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "90 site+x zz")]),
    ("cave patch too long", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], " ".join(["90"] * 513))]),
    ("cave patch with open bytes", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 ?? 90 ??90"), S(["cheats", "id=no_reload", "cave"], "@0 @1 80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("open bytes without cave", [S(["cheats", "id=no_reload", "original"], "74 ??"), S(["cheats", "id=no_reload", "bytes"], "90 90")]),
    ("cave copies past original", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "@5 80 3D slot 00 0F 85 site+5 E9 site+7")]),
    ("patch value without cave", [S(["cheats", "id=no_reload", "value"], "gold")]),
    ("cave slot value not a pointer", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7"), S(["cheats", "id=no_reload", "value"], "gold")]),
    ("cave slot value of a 32-bit game", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7"), S(["values", "ship32"], {"type": "u32", "address": "ptr32(0x1000) + 4"}), S(["cheats", "id=no_reload", "value"], "ship32")]),
    ("ptr32 without its address", [S(["values", "ship32"], {"type": "u32", "address": "ptr32() + 4"})]),
    ("ptr32 with two arguments", [S(["values", "ship32"], {"type": "u32", "address": "ptr32(1, 2)"})]),
    ("cave slot value missing", [R(["cheats", "id=no_reload", "bytes"]), S(["cheats", "id=no_reload", "original"], "74 05 90 90 90"), S(["cheats", "id=no_reload", "cave"], "80 3D slot 00 0F 85 site+5 E9 site+7"), S(["cheats", "id=no_reload", "value"], "nope")]),
    ("step zero", [S(["cheats", "id=treasury", "step"], 0)]),
    ("step text", [S(["cheats", "id=treasury", "step"], "1")]),
    ("min bool", [S(["cheats", "id=treasury", "min"], False)]),
    ("mask zero", [S(["cheats", "id=flag_bit", "mask"], 0)]),
    ("mask fraction", [RAW(["cheats", "id=flag_bit", "mask"], "1.5")]),
    ("mask 1.0", [RAW(["cheats", "id=flag_bit", "mask"], "1.0")]),
    ("options empty", [S(["cheats", "id=pick_flags", "options"], [])]),
    ("option missing value", [R(["cheats", "id=pick_flags", "options", 0, "value"])]),
    ("option extra key", [S(["cheats", "id=pick_flags", "options", 0, "v"], 1)]),
    ("option not object", [P(["cheats", "id=pick_flags", "options"], 3)]),
    ("requires text", [S(["cheats", "id=flag_bit", "requires"], "god")]),
    ("requires twice", [S(["cheats", "id=flag_bit", "requires"], ["god", "god"])]),
    ("part of nothing", [S(["cheats", "id=flag_bit", "part_of"], "nobody")]),
    ("part of a number", [S(["cheats", "id=flag_bit", "part_of"], "pick_flags")]),
    ("part of itself", [S(["cheats", "id=god", "part_of"], "god")]),
    ("part of not an id", [S(["cheats", "id=god", "part_of"], 3)]),
    ("requires empty", [S(["cheats", "id=god", "requires"], [])]),
    ("hotkey F25", [S(["cheats", "id=god", "hotkey"], "F25")]),
    ("hotkey lowercase", [S(["cheats", "id=god", "hotkey"], "ctrl+F1")]),
    ("hotkey empty", [S(["cheats", "id=god", "hotkey"], "")]),
    ("name trailing newline", [S(["cheats", "id=god", "name"], "God\n")]),
    ("description empty", [S(["cheats", "id=god", "description"], "")]),
    ("cheat unknown key", [S(["cheats", "id=god", "valu"], "god")]),
    ("cheat extra combo key", [S(["cheats", "id=god", "amount"], 1)]),
    ("plugin without command", [R(["cheats", "id=sync", "plugin_command"])]),
    ("cheat id digit", [S(["cheats", "id=god", "id"], "1god")]),
    ("cheats item text", [P(["cheats"], "god")]),
    ("cheat no id", [R(["cheats", "id=sync2", "id"])]),
    # semantic rules
    ("duplicate cheat id", [P(["cheats"], {"id": "god", "name": "God 2", "category": "world", "control": "toggle",
                                           "action": "set", "value": "god", "on": 1, "off": 0})]),
    ("duplicate category id", [P(["categories"], {"id": "world", "name": "World"})]),
    ("category not standard", [S(["categories", 2], {"id": "misc", "name": "Misc"})]),
    ("category wrong name", [S(["categories", 1, "name"], "Economy")]),
    ("category name of another", [S(["categories", 0, "name"], "World")]),
    ("categories out of order", [S(["categories", 0], {"id": "money", "name": "Money and resources"}),
                                 S(["categories", 1], {"id": "player", "name": "Player"})]),
    ("categories out of order and one unused", [P(["categories"], {"id": "items", "name": "Items and equipment"})]),
    ("unknown category", [S(["cheats", "id=god", "category"], "cars")]),
    ("unknown value", [S(["cheats", "id=freeze_gold", "value"], "golds")]),
    ("requires missing", [S(["cheats", "id=flag_bit", "requires"], ["nothing"])]),
    ("requires non toggle", [S(["cheats", "id=flag_bit", "requires"], ["treasury"])]),
    ("requires itself", [S(["cheats", "id=god", "requires"], ["god"])]),
    ("requires cycle", [S(["cheats", "id=god", "requires"], ["flag_bit"])]),
    ("min greater than max", [S(["cheats", "id=treasury", "min"], 10), S(["cheats", "id=treasury", "max"], 5)]),
    ("multiply min greater", [S(["cheats", "id=speed", "min"], 10), S(["cheats", "id=speed", "max"], 5)]),
    ("max out of i32", [RAW(["cheats", "id=gold", "max"], "1e10")]),
    ("max int out of i32", [S(["cheats", "id=gold", "max"], 2147483648)]),
    ("step fraction", [S(["cheats", "id=gold", "step"], 0.5)]),
    ("to fraction", [S(["cheats", "id=set_gold", "to"], 2.5)]),
    ("on out of bool", [S(["cheats", "id=god", "on"], 2)]),
    ("option out of u8", [S(["cheats", "id=pick_flags", "options", 1, "value"], 256)]),
    ("option name twice", [S(["cheats", "id=pick_flags", "options", 1, "name"], "None")]),
    ("mask too wide", [S(["cheats", "id=flag_bit", "mask"], 256)]),
    ("bits on float", [S(["cheats", "id=flag_bit", "value"], "treasury")]),
    ("amount fraction", [S(["cheats", "id=add_gold_100", "amount"], 1.5)]),
    ("amount zero", [S(["cheats", "id=add_gold_100", "amount"], 0)]),
    ("amount too big", [S(["cheats", "id=add_gold_100", "amount"], 4294967296)]),
    ("amount negative ok", [S(["cheats", "id=add_gold_100", "amount"], -4294967295)]),
    ("add on bool", [S(["cheats", "id=add_gold_100", "value"], "god")]),
    ("slider on bool", [S(["cheats", "id=pop_slider", "value"], "god")]),
    ("duplicate hotkey", [S(["cheats", "id=set_gold", "hotkey"], "Ctrl+F5")]),
    ("duplicate hotkey other order", [S(["cheats", "id=god", "hotkey"], "Shift+Ctrl+F7"),
                                      S(["cheats", "id=set_gold", "hotkey"], "Ctrl+Shift+F7")]),
    ("repeated modifier", [S(["cheats", "id=set_gold", "hotkey"], "Ctrl+Ctrl+F6")]),
    ("site is a value sig", [S(["cheats", "id=no_reload", "site"], "game_off_world")]),
    ("site missing", [S(["cheats", "id=no_reload", "site"], "nowhere")]),
    ("bytes length", [S(["cheats", "id=no_reload", "bytes"], "90")]),
    ("no trainer plugin", [S(["trainer", "plugin"], None), S(["trainer", "multiplayer"], "local")]),
    ("plugin policy without plugin", [S(["trainer", "plugin"], None)]),
    ("refers to itself", [S(["values", "gold", "address"], A + " + ${gold}")]),
    ("value cycle", [S(["values", "a"], {"type": "i32", "address": "${b}"}),
                     S(["values", "b"], {"type": "i32", "address": "${a}"})]),
    ("value cycle of three", [S(["values", "a"], {"type": "i32", "address": "${b} + 1"}),
                              S(["values", "b"], {"type": "i32", "address": "${c}"}),
                              S(["values", "c"], {"type": "i32", "address": "2 * ${a}"})]),
    ("ref to missing value", [S(["values", "gold", "address"], A + " + ${nothing}")]),
    ("ref to float value", [S(["values", "gold", "address"], A + " + ${treasury}")]),
    ("unknown signature", [S(["values", "gold", "address"], A + " + no_such_sig")]),
    ("signature case", [S(["values", "gold", "address"], "[[[G_GAME] + game_off_world] + world_off_countries] + 4")]),
    ("address incomplete", [S(["values", "gold", "address"], A + " + ")]),
    ("address bracket", [S(["values", "gold", "address"], "[g_game")]),
    ("unused category", [P(["categories"], {"id": "game", "name": "Game"})]),
    # capture signatures (the entries are added to the sigs.ini of the case)
    ("capture ok", [S(["values", "cap"], {"type": "f64", "address": "cap_ok + 0x38"}),
                    P(["cheats"], {"id": "cap_set", "name": "Captured", "category": "world", "control": "number",
                                   "action": "set", "value": "cap", "min": 0, "max": 100, "step": 1})],
     CAP % ("cap_ok", "48 89 5C 24 08 57 48 83 EC 20", "", "rcx", "5", "live = 2000")),
    ("capture ok with offset and r15", [], CAP % ("cap_ok", "E8 ? ? ? ? 48 89 5C 24 08 57", "+5", "R15", "6", "")),
    ("capture without register", [], (CAP % ("cap_bad", "48 89 5C 24 08", "", "", "5", "")).replace("register = \n", "")),
    ("capture bad register", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "cx", "5", "")),
    ("capture 32-bit register", [], CAP % ("cap_ok32", "55 89 E5 83 EC 3C", "", "ecx", "6", "")),
    ("capture without steal", [], (CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "", "")).replace("steal    = \n", "")),
    ("capture steal too small", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "4", "")),
    ("capture steal too big", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "33", "")),
    ("capture steal text", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "five", "")),
    ("capture live too small", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "5", "live = 50")),
    ("capture live text", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "5", "live = soon")),
    ("capture with rva", [], CAP % ("cap_bad", "48 89 5C 24 08", "", "rcx", "5", "rva = 0x1234")),
    ("capture resolve rip", [], CAP % ("cap_bad", "48 89 5C 24 08", "+3 rip", "rcx", "5", "")),
    ("capture wildcard in stolen bytes", [], CAP % ("cap_bad", "48 89 ? 24 08 57", "", "rcx", "5", "")),
    ("capture pattern too short", [], CAP % ("cap_bad", "48 89 5C 24 08", "+2", "rcx", "5", "")),
    ("capture several problems", [], CAP % ("cap_bad", "48 89 ? 24", "+1 rip", "xmm0", "0", "live = 1")),
    ("patch site is a capture", [S(["cheats", "id=no_reload", "site"], "cap_ok")],
     CAP % ("cap_ok", "48 89 5C 24 08 57 48 83 EC 20", "", "rcx", "5", "")),
    ("big ints", [S(["values", "big"], {"type": "u64", "address": "target.exe + 8"}),
                  P(["cheats"], {"id": "big_set", "name": "Big", "category": "world", "control": "button",
                                 "action": "set", "value": "big", "to": 18446744073709551615}),
                  P(["cheats"], {"id": "big_bad", "name": "Big bad", "category": "world", "control": "button",
                                 "action": "set", "value": "big", "to": 18446744073709551616}),
                  P(["cheats"], {"id": "big_neg", "name": "Big neg", "category": "world", "control": "button",
                                 "action": "set", "value": "big", "to": -1})]),
    ("i64 bounds", [S(["values", "s64"], {"type": "i64", "address": "target.exe + 8"}),
                    P(["cheats"], {"id": "s_lo", "name": "Lo", "category": "world", "control": "button",
                                   "action": "set", "value": "s64", "to": -9223372036854775808}),
                    P(["cheats"], {"id": "s_hi", "name": "Hi", "category": "world", "control": "button",
                                   "action": "set", "value": "s64", "to": 9223372036854775808}),
                    {"op": "append_raw", "path": ["cheats"], "text": '{"id": "s_f", "name": "F", "category": "world", "control": "button", "action": "set", "value": "s64", "to": 9.3e18}'}]),
]

def apply(doc, edits):
    for e in edits:
        if e["op"] == "replace_doc":
            doc = copy.deepcopy(e["value"])
            continue
        path = e["path"]
        obj = doc
        for seg in path[:-1] if e["op"] not in ("append", "append_raw") else path:
            obj = find(obj, seg)
        if e["op"] == "set":
            setk(obj, path[-1], copy.deepcopy(e["value"]))
        elif e["op"] == "set_raw":
            setk(obj, path[-1], loads(e["text"]))
        elif e["op"] == "remove":
            if isinstance(obj, dict): del obj[path[-1]]
            else: del obj[path[-1]]
        elif e["op"] == "append":
            obj.append(copy.deepcopy(e["value"]))
        elif e["op"] == "append_raw":
            obj.append(loads(e["text"]))
    return doc

def find(obj, seg):
    if isinstance(seg, str) and seg.startswith("id="):
        return next(c for c in obj if isinstance(c, dict) and c.get("id") == seg[3:])
    return obj[seg]

def setk(obj, seg, v):
    if isinstance(seg, str) and seg.startswith("id="):
        i = next(i for i, c in enumerate(obj) if isinstance(c, dict) and c.get("id") == seg[3:])
        obj[i] = v
    else:
        obj[seg] = v

with open(os.path.join(DATA, "sigs.ini"), encoding="utf-8") as f:
    sigs_text = f.read()
sigs = SigsFile.parse(sigs_text)
out_cases = []
for case in cases:
    name, edits = case[0], case[1]
    extra = case[2] if len(case) > 2 else ""
    doc = apply(copy.deepcopy(base), edits)
    probs = [str(p) for p in validate(doc, SigsFile.parse(sigs_text + "\n" + extra) if extra else sigs)]
    probs = [p.replace("than this tool knows (1); update Paradox RE", "than this engine knows (1); update Paradox") for p in probs]
    out_cases.append({"name": name, "edits": edits, "expect": probs, **({"sigs": extra} if extra else {})})
    if name == "base is clean":
        assert probs == [], probs

doc = {"x_note": "Cheat file validation cases. The C++ validator (engine/tests/test_cheatfile.cpp) must report exactly 'expect' (in order) for 'base' after 'edits'. The expectations were produced by Paradox RE's validate() (tools/paradox-re/paradox_re/cheatfile.py) with the test target's sigs.ini; the only intended difference is the 'format is newer' message, which names the engine instead of Paradox RE. A case's 'sigs' is text appended to that sigs.ini for the case. Edit paths: object keys, array indexes, or id=<cheat id>. set_raw/append_raw keep the exact number text. Regenerate with engine/tests/gen_cheatfile_cases.py.",
       "base": base, "cases": out_cases}
with open(os.path.join(REPO, "engine", "tests", "data", "cheatfile_cases.json"), "w", encoding="ascii", newline="\n") as f:
    json.dump(doc, f, indent=1, ensure_ascii=True)
    f.write("\n")
print(len(out_cases), "cases written")
