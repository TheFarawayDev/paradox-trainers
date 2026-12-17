#include "core/helper.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace paradox::app {

namespace {

std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool StartsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

std::string Plural(int n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

// ---------------------------------------------------------------- words
const std::set<std::string>& StopWords()
{
    static const std::set<std::string> k = {
        "a", "an", "the", "i", "im", "me", "my", "mine", "we", "you", "your", "it", "its", "is", "are", "was", "were", "be", "been",
        "am", "do", "does", "did", "to", "of", "in", "on", "at", "for", "with", "and", "or", "so", "if", "this", "that", "there",
        "what", "why", "how", "when", "where", "which", "who", "can", "could", "should", "would", "will", "just", "still", "some",
        "any", "all", "get", "got", "about", "from", "into", "by", "as", "please", "paradox", "trainer", "game", "games", "app",
        "one", "thing", "things", "need", "want", "know", "tell", "use", "using", "used", "make", "after", "before", "then",
        "than", "but", "also", "very", "really", "anymore", "now", "here", "like", "way", "help"};
    return k;
}

// Synonyms and spelling variants -> the word the topics use. Applied after stemming.
const std::map<std::string, std::string>& Synonyms()
{
    static const std::map<std::string, std::string> k = {
        // something is wrong
        {"work", "broken"}, {"wont", "broken"}, {"doesnt", "broken"}, {"dont", "broken"}, {"didnt", "broken"},
        {"cant", "broken"}, {"fail", "broken"}, {"nothing", "broken"}, {"happen", "broken"}, {"wrong", "broken"},
        {"stuck", "broken"}, {"problem", "broken"}, {"issue", "broken"}, {"bug", "broken"}, {"error", "broken"},
        {"not", "broken"}, {"crash", "crash"}, {"freez", "freeze"},
        // keys
        {"key", "hotkey"}, {"keybind", "hotkey"}, {"bind", "hotkey"}, {"shortcut", "hotkey"}, {"keyboard", "hotkey"},
        {"rebind", "hotkey"}, {"f1", "hotkey"}, {"f5", "hotkey"}, {"numpad", "hotkey"},
        // hotkey sounds
        {"beep", "sound"}, {"tone", "sound"}, {"noise", "sound"}, {"audio", "sound"}, {"chime", "sound"}, {"mute", "sound"},
        // favourites, pinned cheats and play time
        {"favorite", "favourite"}, {"fav", "favourite"}, {"star", "favourite"}, {"pinn", "pin"}, {"unpin", "pin"},
        {"hour", "playtime"}, {"minute", "playtime"}, {"long", "playtime"},
        // saving cheats
        {"preset", "presets"}, {"save", "presets"}, {"saved", "presets"}, {"saving", "presets"}, {"profile", "presets"},
        {"loadout", "presets"}, {"remember", "presets"}, {"restore", "presets"},
        // attaching
        {"connect", "attach"}, {"detect", "attach"}, {"hook", "attach"}, {"recogni", "attach"}, {"recognise", "attach"},
        {"recognize", "attach"}, {"wait", "attach"}, {"waiting", "attach"}, {"attached", "attach"},
        // versions
        {"patch", "update"}, {"version", "update"}, {"build", "update"}, {"verifi", "update"}, {"verified", "update"},
        {"verify", "update"}, {"outdat", "update"}, {"outdated", "update"}, {"latest", "update"},
        // safety
        {"banned", "ban"}, {"safe", "ban"}, {"safety", "ban"}, {"risk", "ban"}, {"risky", "ban"}, {"legit", "ban"},
        {"allowed", "ban"}, {"account", "ban"},
        {"anticheat", "anticheat"}, {"eac", "anticheat"}, {"battleye", "anticheat"}, {"vac", "anticheat"},
        {"easyanticheat", "anticheat"}, {"vanguard", "anticheat"},
        // multiplayer
        {"online", "multiplayer"}, {"coop", "multiplayer"}, {"friend", "multiplayer"}, {"lan", "multiplayer"},
        {"sync", "multiplayer"}, {"desync", "multiplayer"}, {"server", "multiplayer"}, {"mp", "multiplayer"},
        {"player", "multiplayer"}, {"host", "multiplayer"},
        // permissions
        {"administrator", "admin"}, {"elevat", "admin"}, {"elevated", "admin"}, {"permission", "admin"}, {"denied", "admin"},
        {"access", "admin"}, {"uac", "admin"},
        // antivirus
        {"virus", "antivirus"}, {"defender", "antivirus"}, {"malware", "antivirus"}, {"trojan", "antivirus"},
        {"flag", "antivirus"}, {"flagged", "antivirus"}, {"quarantin", "antivirus"}, {"quarantine", "antivirus"},
        {"smartscreen", "antivirus"}, {"unsigned", "antivirus"},
        // unavailable
        {"gray", "grey"}, {"greyed", "grey"}, {"grayed", "grey"}, {"disabled", "grey"}, {"unavailable", "grey"},
        {"faded", "grey"}, {"locked", "grey"}, {"unclickable", "grey"},
        // undo
        {"revert", "undo"}, {"restore", "undo"}, {"reset", "undo"}, {"off", "undo"}, {"stop", "undo"}, {"disable", "undo"},
        {"back", "undo"}, {"remov", "undo"},
        // saves
        {"savegame", "save"}, {"progress", "save"}, {"corrupt", "save"}, {"backup", "save"},
        // adding games
        {"missing", "add"}, {"manual", "add"}, {"exe", "add"}, {"install", "add"}, {"installed", "add"}, {"steam", "add"},
        {"epic", "add"}, {"gog", "add"}, {"library", "add"}, {"list", "add"}, {"show", "add"},
        // new trainers
        {"request", "request"}, {"support", "request"}, {"suggest", "request"}, {"new", "request"}, {"add", "add"},
        // settings
        {"setting", "settings"}, {"folder", "settings"}, {"config", "settings"}, {"ini", "settings"}, {"stored", "settings"},
        {"store", "settings"}, {"saved", "settings"},
        // cheat kinds
        {"frozen", "freeze"}, {"lock", "freeze"}, {"infinite", "freeze"}, {"unlimited", "freeze"}, {"toggle", "freeze"},
        {"number", "value"}, {"amount", "value"}, {"slider", "value"}, {"type", "value"}, {"money", "value"},
        {"gold", "value"}, {"health", "value"},
        // getting started
        {"start", "start"}, {"begin", "start"}, {"first", "start"}, {"beginner", "start"}, {"tutorial", "start"},
        {"guide", "start"}, {"setup", "start"}, {"launch", "start"}, {"play", "start"}, {"open", "start"},
        // running
        {"running", "running"}, {"process", "running"}, {"autoopen", "running"}, {"automatic", "running"},
        {"automatically", "running"},
    };
    return k;
}

std::string Stem(std::string w)
{
    auto cut = [&](const char* suf) {
        const size_t n = std::char_traits<char>::length(suf);
        if (w.size() > n + 3 && w.compare(w.size() - n, n, suf) == 0) {
            w.resize(w.size() - n);
            return true;
        }
        return false;
    };
    if (cut("ing") || cut("ed") || cut("es")) return w;
    if (w.size() > 4 && w.back() == 's' && w[w.size() - 2] != 's') w.pop_back();
    return w;
}

// ---------------------------------------------------------------- the knowledge base
std::vector<HelpTopic> BuildTopics()
{
    std::vector<HelpTopic> t;
    t.push_back({"start", "Get started with a trainer",
                 "Pick the game, start it, and turn cheats on from its page or with their keys.",
                 {"Open the game from the Library. Games with a trainer show how many cheats it has.",
                  "Press Play, or start the game yourself. Paradox attaches by itself as soon as the game is running; you do not need to "
                  "start Paradox first or as a separate step.",
                  "Turn a cheat on with its switch, type a number and press Enter, or press its key while you play. Keys work while the "
                  "game is in front.",
                  "Closing Paradox or the game turns every cheat off and puts the game's code back the way it was."},
                 {"start", "how start", "get started", "first time", "begin"},
                 {"hotkeys", "cheat_kinds", "undo"}});
    t.push_back({"hotkeys", "Use and change hotkeys",
                 "Each cheat can have a key that works while you play.",
                 {"The key of each cheat is on the right of its row. Press it in the game to turn the cheat on or off, or to use it once.",
                  "To change a key, click it, then press the new key, with Ctrl, Shift or Alt if you like. Esc cancels; Backspace removes "
                  "the key.",
                  "Your keys are saved for each game in the settings folder and come back next time.",
                  "If another program already uses a key, Paradox still catches it with a keyboard hook, or tells you on the row that the "
                  "key cannot be used. Pick a different one then.",
                  "A short tone tells you what a key did while the game covers Paradox: one when a cheat goes on, one when it goes off, "
                  "and a lower one when the key could not do anything. \"Hotkey sounds\" in Settings turns the tones off."},
                 {"hotkey", "change hotkey", "hotkey broken", "press", "keycap", "sound", "hotkey sound"},
                 {"cheat_kinds", "not_attaching"}});
    t.push_back({"cheat_kinds", "Switches, numbers and buttons",
                 "What each kind of cheat does when you use it.",
                 {"Switch: stays on until you turn it off. Values such as infinite health are written about ten times a second while "
                  "it is on.",
                  "Number or slider: type a value and press Enter (or let go of the slider). It is written once; the game may change it "
                  "again later.",
                  "Button: does its job once each time, such as adding 1,000 gold.",
                  "List: picks one of a few options. Its key steps to the next option."},
                 {"freeze", "value", "switch", "button", "list", "slider", "set value"},
                 {"undo", "greyed"}});
    t.push_back({"presets", "Save your cheats and bring them back",
                 "Presets keep named sets of switches; Remember cheats brings back the ones you used last.",
                 {"Presets: turn on the switches you want, press Presets at the top of the trainer, type a name and press Save. "
                  "Apply on a preset turns its switches on and every other switch off.",
                  "Remember cheats: with it on, the switches that were on come back on by themselves the next time Paradox attaches to "
                  "the game.",
                  "Both are kept per game in your settings folder. A switch that needs a warning accepted first, or that is not "
                  "available in your game version, is skipped and Paradox says so.",
                  "Numbers you typed and buttons are not part of a preset: they act once and the game changes the value again."},
                 {"presets", "save cheats", "remember cheats", "keep cheats"},
                 {"cheat_kinds", "undo"}});
    t.push_back({"favourites", "Favorite games and pinned cheats",
                 "Keep the games and cheats you use most at the top.",
                 {"Click the star on a game's card or next to its name to make it a favorite. Favorites come first in your library. "
                  "Click the star again to take it off.",
                  "On a trainer's page, point at a cheat and click its pin. Pinned cheats also show in a Pinned card at the top of the "
                  "page, with the same controls and keys. Each one stays in its category too.",
                  "Favorites and pins are saved on this PC with your other settings."},
                 {"favourite", "pin", "pin cheat", "favourite game", "top"},
                 {"hotkeys", "presets", "settings"}});
    t.push_back({"playtime", "Play time",
                 "Paradox counts how long a game runs while Paradox is open.",
                 {"A game's page shows the time under Play time, with the day you last played.",
                  "It is Paradox's own count. It starts the first time Paradox sees the game running, so it can be lower than the "
                  "total your store or the game shows.",
                  "The count is kept in the settings folder on this PC and is never sent anywhere."},
                 {"playtime", "play time", "time played", "last played", "counted"},
                 {"running", "settings"}});
    t.push_back({"greyed", "Why a cheat is greyed out",
                 "A greyed-out cheat cannot run right now; hovering it says why.",
                 {"Hover the cheat to see the reason. The usual ones:",
                  "Not attached: start the game first. Cheats wake up when Paradox attaches.",
                  "Signature not found: the game was updated and this cheat's code moved. The rest of the trainer still works; the "
                  "cheat comes back when the trainer is updated.",
                  "Online session: Paradox saw an online session in a game marked single player, so its cheats are off.",
                  "Plugin required: this cheat needs a game plugin that ships in a later version of Paradox."},
                 {"grey", "grey broken", "cheat broken", "click"},
                 {"update", "not_attaching", "multiplayer"}});
    t.push_back({"not_attaching", "Paradox does not attach",
                 "Paradox attaches when the game's exe is running; a few things can stop it.",
                 {"Make sure the game itself is running, not only its launcher. Paradox looks for the exe named on the game page.",
                  "If the game runs as administrator, Paradox has to run as administrator too, or Windows will not let it read the game.",
                  "Paradox never attaches to a game that has anti-cheat loaded. That is on purpose and cannot be turned off.",
                  "If you clicked Detach, click Attach to use the cheats again."},
                 {"attach", "attach broken", "broken", "waiting", "nothing happen", "not attach"},
                 {"admin", "anticheat", "update"}});
    t.push_back({"update", "After a game update",
                 "A new game version can move code a cheat depends on.",
                 {"Paradox checks your game version against the versions the trainer was tested on. \"Not verified on your game "
                  "version\" means yours is not one of them yet.",
                  "Paradox finds each cheat's code by its shape, not by a fixed address, so most cheats keep working after an update. A "
                  "cheat whose code is not found is greyed out instead of guessing.",
                  "Trainer updates come with app updates, and Paradox updates itself: it looks for a newer version when it starts and "
                  "installs it the next time it starts. The Updates page shows where that stands. Until then, use the cheats that still work."},
                 {"update", "update broken", "not verified", "new version"},
                 {"greyed", "saves"}});
    t.push_back({"safety", "Is it safe to use",
                 "Paradox is for single-player games and stays away from anti-cheat.",
                 {"Paradox works from outside the game: it does not change the game's files on disk and does not inject anything into "
                  "the game for normal cheats.",
                  "It refuses to attach to any game that has anti-cheat loaded, so it is not for online competitive games.",
                  "When you close it, frozen values stop and changed code is put back.",
                  "Values you set can end up in your save, so keep a backup save before big changes."},
                 {"ban", "anticheat", "safe"},
                 {"anticheat", "saves", "antivirus"}});
    t.push_back({"anticheat", "Games with anti-cheat",
                 "Paradox will not attach to a game while an anti-cheat is loaded.",
                 {"When the game loads an anti-cheat module (EasyAntiCheat, BattlEye and others), Paradox stops and says which one it "
                  "found.",
                  "There is no setting to get around it. Some games offer an offline mode without anti-cheat; if the anti-cheat is not "
                  "loaded there, Paradox can attach."},
                 {"anticheat", "anticheat broken"},
                 {"safety", "multiplayer"}});
    t.push_back({"multiplayer", "Multiplayer and playing with friends",
                 "Only some games support cheats in multiplayer. Each game in your library says how.",
                 {"Games marked \"Synced, all players need Paradox\" support multiplayer when every player runs Paradox with the same "
                  "trainer version. If someone is missing it, or has another version, the game goes out of sync.",
                  "Games marked \"Works in co-op\" need Paradox only on your PC. Cheats for the world may work only for the host. Ask "
                  "your friends first.",
                  "Games marked \"Single player\" are for single player only. Turn every cheat off before you play online; Paradox does "
                  "not do that for you yet.",
                  "Paradox never supports games with anti-cheat, online or offline."},
                 {"multiplayer", "multiplayer broken", "with friend"},
                 {"anticheat", "safety"}});
    t.push_back({"admin", "Run Paradox as administrator",
                 "Needed only when the game itself runs as administrator.",
                 {"Windows does not let a normal program read a program that runs as administrator. If the game is started that way, "
                  "Paradox waits forever or reports that access was denied.",
                  "Close Paradox, right-click it and choose Run as administrator. Better still, start the game normally if it does not "
                  "need administrator rights."},
                 {"admin", "admin broken"},
                 {"not_attaching"}});
    t.push_back({"antivirus", "Antivirus warnings",
                 "Programs that change other programs' memory are sometimes flagged.",
                 {"A trainer writes into another program's memory, which is also what some malware does, so a scanner may warn about it.",
                  "Get Paradox only from its download page. Paradox is not code-signed yet, so Windows SmartScreen may ask before the "
                  "first start."},
                 {"antivirus"},
                 {"safety"}});
    t.push_back({"undo", "Turn cheats off and undo changes",
                 "Switches undo themselves; values you set stay until you change them.",
                 {"Turn a switch off and its value stops being frozen; changed code is put back.",
                  "Detach, closing Paradox, or closing the game turns every switch off at once.",
                  "A number you typed or a button you pressed changed the value once. Set it back yourself, or load a save from before."},
                 {"undo", "turn off", "everything off"},
                 {"saves", "cheat_kinds"}});
    t.push_back({"saves", "Protect your saves",
                 "Changed values can be saved into your save file.",
                 {"Before trying a cheat that changes a lot (money, resources, the world), copy your save or make a new save slot.",
                  "Cheats that can damage a save ask you to confirm first."},
                 {"save", "save broken", "crash"},
                 {"undo"}});
    t.push_back({"add_game", "Add a game Paradox did not find",
                 "Steam, Epic Games and GOG games are found by themselves; others can be added by hand.",
                 {"In the Library, click Add game and pick the game's exe. If Paradox has a trainer for that exe, it is matched to it.",
                  "Paradox only reads the stores' own lists of installed games; it does not scan your drives.",
                  "Games you add are kept in library.json in the settings folder. Remove one from its page."},
                 {"add", "add broken", "not found", "not show"},
                 {"settings", "request"}});
    t.push_back({"request", "A trainer for a game that has none",
                 "New trainers arrive with catalog updates.",
                 {"Games marked \"Planned\" have a trainer on the way. The list of supported games on the Paradox website shows what is planned.",
                  "Paradox never makes trainers for games with anti-cheat or for online games."},
                 {"request", "request trainer", "no trainer", "new game"},
                 {"add_game"}});
    t.push_back({"settings", "Where settings are kept",
                 "Everything Paradox saves is in one folder.",
                 {"Settings has an Open folder button. Inside: one file per game with your keys and accepted warnings (games\\<game>.ini), "
                  "your own games (library.json) and the app settings (paradox.ini).",
                  "Deleting a game's file there puts its keys back to the trainer's defaults."},
                 {"settings"},
                 {"hotkeys", "running"}});
    t.push_back({"running", "How Paradox sees running games",
                 "It reads the names of running programs every two seconds, nothing more.",
                 {"Paradox compares the names of running programs with your library to show what is running. It does not open those "
                  "programs; only the trainer you open attaches to its game.",
                  "With \"Open the trainer when a game starts\" on (Settings), the game's page opens by itself when you start a game "
                  "that has a trainer."},
                 {"running", "running attach", "auto open"},
                 {"not_attaching", "settings"}});
    return t;
}

void Add(std::vector<Finding>& out, Severity s, std::string title, std::string detail, std::string topic, std::string action = {},
         std::string label = {})
{
    out.push_back(Finding{s, std::move(title), std::move(detail), std::move(topic), std::move(action), std::move(label)});
}

std::string FirstHotkeys(const HelpContext& c, size_t max)
{
    std::string s;
    size_t n = 0;
    for (const HelpCheat& ch : c.cheats) {
        if (ch.hotkey.empty() || !ch.available) continue;
        s += (n ? ", " : "") + ch.hotkey + " " + ch.name;
        if (++n == max) break;
    }
    return s;
}

}  // namespace

const char* severityName(Severity s)
{
    switch (s) {
    case Severity::Ok: return "ok";
    case Severity::Info: return "info";
    case Severity::Warn: return "warn";
    case Severity::Problem: return "problem";
    }
    return "info";
}

const std::vector<HelpTopic>& helpTopics()
{
    static const std::vector<HelpTopic> k = BuildTopics();
    return k;
}

const HelpTopic* findTopic(const std::string& id)
{
    for (const HelpTopic& t : helpTopics())
        if (t.id == id) return &t;
    return nullptr;
}

namespace {

// The words synonyms map to: kept as they are (never stemmed).
const std::set<std::string>& Canonical()
{
    static const std::set<std::string> k = [] {
        std::set<std::string> c;
        for (const auto& [from, to] : Synonyms()) c.insert(to);
        return c;
    }();
    return k;
}

// A word as the topics know it: itself, a synonym of a simple variant of it, or its stem.
std::string Canon(const std::string& w)
{
    if (Canonical().count(w)) return w;
    const auto& syn = Synonyms();
    auto ends = [&](const char* suf) {
        const size_t n = std::char_traits<char>::length(suf);
        return w.size() > n + 2 && w.compare(w.size() - n, n, suf) == 0;
    };
    std::vector<std::string> cands = {w};
    if (ends("s")) cands.push_back(w.substr(0, w.size() - 1));
    if (ends("es")) cands.push_back(w.substr(0, w.size() - 2));
    if (ends("ed")) {
        cands.push_back(w.substr(0, w.size() - 1));   // updated -> update
        cands.push_back(w.substr(0, w.size() - 2));   // banned -> bann, crashed -> crash
        if (w.size() > 5 && w[w.size() - 3] == w[w.size() - 4]) cands.push_back(w.substr(0, w.size() - 3));   // banned -> ban
    }
    if (ends("ing")) {
        cands.push_back(w.substr(0, w.size() - 3));
        cands.push_back(w.substr(0, w.size() - 3) + "e");
        if (w.size() > 6 && w[w.size() - 4] == w[w.size() - 5]) cands.push_back(w.substr(0, w.size() - 4));   // running -> run
    }
    for (const std::string& c : cands) {
        if (Canonical().count(c)) return c;
        if (auto it = syn.find(c); it != syn.end()) return it->second;
    }
    return Stem(w);
}

}  // namespace

std::vector<std::string> normalizeWords(const std::string& text)
{
    std::vector<std::string> raw;
    std::string cur;
    auto flush = [&] {
        if (!cur.empty()) raw.push_back(cur);
        cur.clear();
    };
    const std::string low = Lower(text);
    for (const char c : low) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) cur.push_back(c);
        else if (c == '\'') continue;   // don't -> dont
        else flush();
    }
    flush();
    std::vector<std::string> out;
    for (size_t i = 0; i < raw.size(); ++i) {
        // "anti cheat" / "anti-cheat" -> anticheat
        if (raw[i] == "anti" && i + 1 < raw.size() && (raw[i + 1] == "cheat" || raw[i + 1] == "cheats")) {
            out.push_back("anticheat");
            ++i;
            continue;
        }
        if (StopWords().count(raw[i])) continue;
        out.push_back(Canon(raw[i]));
    }
    return out;
}

// ---------------------------------------------------------------- setup check
std::vector<Finding> diagnose(const HelpContext& c)
{
    std::vector<Finding> f;
    if (!c.catalogLoaded)
        Add(f, Severity::Problem, "The game catalog did not load", "Paradox cannot list trainers without games\\catalog.json next to the app. "
            "Reinstalling Paradox puts it back.", "", "settings", "Open settings");
    for (const std::string& p : c.detectionProblems) Add(f, Severity::Warn, "A game store list could not be read", p, "add_game");

    if (!c.hasGame()) {
        if (c.catalogLoaded && c.installedGames == 0)
            Add(f, Severity::Info, "No installed games found", "Paradox found no games in Steam, Epic Games or GOG. Add one by picking its exe.",
                "add_game", "add_game", "Add game");
        if (!c.runningGames.empty())
            Add(f, Severity::Ok, c.runningGames.front() + " is running", "Open its page to use the trainer.", "running");
        if (f.empty())
            Add(f, Severity::Ok, "Everything looks fine", "Pick a game in the Library to check its trainer.", "start", "library", "Library");
        std::stable_sort(f.begin(), f.end(), [](const Finding& a, const Finding& b) { return a.severity > b.severity; });
        return f;
    }

    const std::string& g = c.gameName;
    if (c.inGame) {
        const std::string key = c.menuKey.empty() ? std::string("Insert") : c.menuKey;
        if (c.running)
            Add(f, Severity::Info, g + " is running", "Its trainer runs inside the game. Press Load trainer on the game page if you have not yet, then " +
                key + " in the game to open the menu.", "start", "open_trainer", "Game page");
        else
            Add(f, Severity::Info, "The trainer for " + g + " runs inside the game", "Press Play with trainer on the game page. Paradox starts the game "
                "and loads the trainer; press " + key + " in the game to open its menu.", "start", "open_trainer", "Game page");
    } else if (!c.hasTrainer) {
        if (c.trainerStatus == "legacy")
            Add(f, Severity::Info, g + " uses its own launcher", "Its trainer has not moved into the Paradox app yet. Start it from its own "
                "launcher, as the game page explains.", "request");
        else if (c.trainerStatus == "planned")
            Add(f, Severity::Info, "The trainer for " + g + " is planned", "It is not ready yet. It arrives with a catalog update.", "request");
        else
            Add(f, Severity::Info, "Paradox has no trainer for " + g, "You can keep it in your library; a trainer may come later.", "request");
    }
    // A running (or attached) game is obviously there, wherever it was installed from.
    if (!c.installed && c.inCatalog && !c.running && c.engineState != "attached")
        Add(f, Severity::Warn, g + " was not found on this PC", "Paradox looked in Steam, Epic Games and GOG. If it is installed somewhere "
            "else, add it with Add game.", "add_game", "add_game", "Add game");

    if (c.hasTrainer && !c.trainerOpen)
        Add(f, Severity::Info, "The trainer is not open", "Open the game's page to load its cheats.", "start", "open_trainer", "Open trainer");

    if (c.trainerOpen) {
        const std::string& s = c.engineState;
        const std::string msg = Lower(c.engineMessage);
        const bool denied = msg.find("denied") != std::string::npos || msg.find("access") != std::string::npos;
        if (s == "bad file") {
            Add(f, Severity::Problem, "The cheat file has " + Plural(c.fileErrors, "error", "errors"),
                "No cheats can run until it is fixed. The game page lists each problem.", "");
        } else if (s == "refused") {
            if (!c.antiCheat.empty())
                Add(f, Severity::Problem, "Anti-cheat found: " + c.antiCheat, "Paradox does not attach to games with anti-cheat loaded.", "anticheat",
                    "topic:anticheat", "Why");
            else
                Add(f, Severity::Problem, "Paradox will not attach to this process", c.engineMessage, "not_attaching", "topic:not_attaching", "Why");
        } else if (s == "detached") {
            Add(f, Severity::Info, "Detached", "Every cheat is off. Attach to use them again.", "undo", "attach", "Attach");
        } else if (s == "waiting") {
            if (denied && !c.elevated)
                Add(f, Severity::Problem, "Windows denied access to " + c.process, "The game probably runs as administrator. Run Paradox as "
                    "administrator too.", "admin", "topic:admin", "How");
            else if (c.running)
                Add(f, Severity::Warn, g + " is running but Paradox has not attached yet", c.elevated ? "Give it a few seconds. If it stays like "
                    "this, check that the running exe is " + c.process + "." : "Give it a few seconds. If it stays like this, the game may be "
                    "running as administrator.", "not_attaching", "topic:not_attaching", "Why");
            else
                Add(f, Severity::Info, g + " is not running", "Start it and Paradox attaches by itself.", "start", c.installed ? "play" : "",
                    c.installed ? "Play" : "");
        } else if (s == "attached") {
            Add(f, Severity::Ok, "Attached to " + g, c.buildLabel.empty() ? std::string("Cheats are ready.") : "Game version: " + c.buildLabel + ".",
                "start");
            if (c.build == "not verified")
                Add(f, Severity::Warn, "Not verified on your game version", "Your version is newer or older than the ones this trainer was "
                    "tested on. Cheats whose code was found still work.", "update", "topic:update", "More");
            if (c.signaturesTotal > 0 && c.signaturesOk < c.signaturesTotal) {
                int off = 0;
                for (const HelpCheat& ch : c.cheats) off += ch.available ? 0 : 1;
                Add(f, Severity::Warn, std::to_string(c.signaturesTotal - c.signaturesOk) + " of " + std::to_string(c.signaturesTotal) +
                    " signatures not found", Plural(off, "cheat is", "cheats are") + " greyed out until the trainer is updated.", "greyed",
                    "topic:greyed", "More");
            }
            if (c.onlineBlocked)
                Add(f, Severity::Warn, "Online session: cheats are off", "This game is single player only in Paradox.", "multiplayer");
        }
        // Keys that cannot be used, and keys caught by the hook.
        int hooked = 0;
        for (const HelpCheat& ch : c.cheats) {
            if (StartsWith(ch.hotkeyStatus, "invalid"))
                Add(f, Severity::Warn, "The key for " + ch.name + " cannot be used", ch.hotkeyStatus.substr(ch.hotkeyStatus.find(':') == std::string::npos
                    ? 0 : ch.hotkeyStatus.find(':') + 1) + ". Click the key on its row to pick another.", "hotkeys", "topic:hotkeys", "How");
            hooked += ch.hotkeyStatus == "keyboard hook" ? 1 : 0;
        }
        if (hooked > 0)
            Add(f, Severity::Info, Plural(hooked, "key is", "keys are") + " also used by another program",
                "Paradox still catches them. If something else reacts too, give the cheat another key.", "hotkeys");
        if (c.multiplayer == "plugin" && s == "attached")
            Add(f, Severity::Info, "Multiplayer needs Paradox on every PC", "Everyone must run the same trainer version, or the game goes out "
                "of sync.", "multiplayer", "topic:multiplayer", "More");
    }
    std::stable_sort(f.begin(), f.end(), [](const Finding& a, const Finding& b) { return a.severity > b.severity; });
    return f;
}

// ---------------------------------------------------------------- answers
std::string topicLive(const std::string& id, const HelpContext& c)
{
    if (!c.hasGame()) {
        if (id == "start" && !c.runningGames.empty()) return c.runningGames.front() + " is running: open it in the Library.";
        if (id == "add_game") return "Found right now: " + Plural(c.installedGames, "installed game", "installed games") + ".";
        return {};
    }
    const std::string pre = "For " + c.gameName + " right now: ";
    const std::string& s = c.engineState;
    if (id == "start") {
        if (c.inGame)
            return pre + (c.running ? "press Load trainer on its page, then " : "press Play with trainer on its page, then ") +
                   (c.menuKey.empty() ? std::string("Insert") : c.menuKey) + " in the game.";
        if (!c.hasTrainer) return pre + "there is no trainer in the app yet.";
        if (!c.trainerOpen) return pre + "open its page to load the trainer.";
        if (s == "attached") {
            const std::string keys = FirstHotkeys(c, 2);
            return pre + "attached." + (keys.empty() ? std::string() : " Try " + keys + ".");
        }
        if (s == "waiting") return pre + (c.running ? "the game is running; Paradox is attaching." : "start the game; Paradox is waiting for " + c.process + ".");
        return pre + "the trainer is " + s + ".";
    }
    if (id == "hotkeys") {
        const std::string keys = FirstHotkeys(c, 3);
        return keys.empty() ? std::string() : pre + keys + ".";
    }
    if (id == "greyed") {
        std::string out;
        int n = 0;
        for (const HelpCheat& ch : c.cheats) {
            if (ch.available || ch.reason.empty()) continue;
            out += (n ? "; " : "") + ch.name + ": " + ch.reason;
            if (++n == 2) break;
        }
        if (!out.empty()) return pre + out + ".";
        if (c.trainerOpen && s != "attached") return pre + "cheats wake up when Paradox attaches (it is " + s + ").";
        return c.trainerOpen ? pre + "every cheat is available." : std::string();
    }
    if (id == "not_attaching") {
        if (!c.trainerOpen) return {};
        if (s == "attached") return pre + "attached, nothing to fix.";
        return pre + (c.engineMessage.empty() ? s : c.engineMessage) + (c.running ? "" : " The game is not running.");
    }
    if (id == "update") {
        if (c.build == "verified") return pre + "your game version is verified" + (c.buildLabel.empty() ? "." : " (" + c.buildLabel + ").");
        if (c.build == "not verified")
            return pre + "not verified; " + std::to_string(c.signaturesOk) + " of " + std::to_string(c.signaturesTotal) + " signatures found.";
        return {};
    }
    if (id == "multiplayer") {
        if (c.multiplayer == "plugin") return pre + "synced multiplayer, everyone needs Paradox with the same trainer version.";
        if (c.multiplayer == "blocked") return pre + "single player only; turn cheats off before you play online.";
        if (c.multiplayer == "local") return pre + "works alone and in co-op; friends do not need Paradox, but ask them first.";
        return {};
    }
    if (id == "anticheat") {
        if (!c.antiCheat.empty()) return pre + "found " + c.antiCheat + ".";
        if (s == "attached") return pre + "no anti-cheat found.";
        return {};
    }
    if (id == "admin") {
        if (c.elevated) return "Paradox is running as administrator now.";
        return {};
    }
    if (id == "undo") {
        int on = 0;
        for (const HelpCheat& ch : c.cheats) on += ch.on ? 1 : 0;
        if (c.trainerOpen && s == "attached") return pre + (on ? Plural(on, "switch is", "switches are") + " on." : std::string("no switch is on."));
        return {};
    }
    if (id == "running") {
        if (c.running) return pre + c.process + " is running.";
        return pre + c.process + " is not running.";
    }
    return {};
}

Answer answerFor(const std::string& topicId, const HelpContext& ctx)
{
    Answer a;
    a.topic = findTopic(topicId);
    a.score = a.topic ? 1.0 : 0.0;
    if (a.topic) a.live = topicLive(topicId, ctx);
    return a;
}

namespace {

// Words that say something is wrong: they decide that the setup check leads, but are not content.
bool IsProblemWord(const std::string& w) { return w == "broken" || w == "crash"; }

struct TopicIndex {
    std::vector<std::set<std::string>> words;                  // per topic: content words of keywords and title
    std::vector<std::vector<std::vector<std::string>>> phrases;   // per topic: multi-word keywords
    std::map<std::string, double> idf;
};

const TopicIndex& Index()
{
    static const TopicIndex k = [] {
        TopicIndex ix;
        const auto& topics = helpTopics();
        std::map<std::string, int> df;
        for (const HelpTopic& t : topics) {
            std::set<std::string> ws;
            std::vector<std::vector<std::string>> ph;
            auto addAll = [&](const std::string& text, bool phrase) {
                std::vector<std::string> v;
                for (const std::string& w : normalizeWords(text))
                    if (!IsProblemWord(w)) v.push_back(w);
                ws.insert(v.begin(), v.end());
                if (phrase && v.size() > 1) ph.push_back(v);
            };
            for (const std::string& kw : t.keywords) addAll(kw, true);
            addAll(t.title, false);
            for (const std::string& w : ws) ++df[w];
            ix.words.push_back(std::move(ws));
            ix.phrases.push_back(std::move(ph));
        }
        const double n = static_cast<double>(topics.size());
        for (const auto& [w, d] : df) ix.idf[w] = std::log(1.0 + n / static_cast<double>(d));
        return ix;
    }();
    return k;
}

}  // namespace

std::vector<Answer> ask(const std::string& question, const HelpContext& ctx, size_t max)
{
    std::vector<Answer> out;
    const std::vector<std::string> words = normalizeWords(question);
    if (words.empty()) return out;
    bool problem = false;
    std::set<std::string> qset;
    for (const std::string& w : words) {
        if (IsProblemWord(w)) problem = true;
        else qset.insert(w);
    }

    // Topics that explain what the setup check finds right now; they lead when the question says
    // that something is wrong.
    std::map<std::string, double> boost;
    if (problem) {
        for (const Finding& f : diagnose(ctx)) {
            if (f.topic.empty()) continue;
            const double w = f.severity == Severity::Problem ? 4.0 : f.severity == Severity::Warn ? 3.0 : f.severity == Severity::Info ? 1.0 : 0.0;
            boost[f.topic] = std::max(boost[f.topic], w);
        }
    }

    const TopicIndex& ix = Index();
    const auto& topics = helpTopics();
    for (size_t i = 0; i < topics.size(); ++i) {
        double score = 0;
        for (const std::string& w : qset)
            if (ix.words[i].count(w)) score += 2.0 * ix.idf.at(w);
        for (const auto& ph : ix.phrases[i]) {
            bool all = true;
            for (const std::string& w : ph) all = all && qset.count(w);
            if (all) score += 1.0;
        }
        if (auto it = boost.find(topics[i].id); it != boost.end()) score += it->second;
        if (score <= 0.0) continue;
        out.push_back(Answer{&topics[i], score, {}});
    }
    // "It doesn't work" and nothing else to go on: the usual causes.
    if (out.empty() && problem)
        for (const char* id : {"not_attaching", "greyed", "hotkeys"}) out.push_back(Answer{findTopic(id), 0.1, {}});
    std::stable_sort(out.begin(), out.end(), [](const Answer& a, const Answer& b) { return a.score > b.score; });
    if (out.size() > max) out.resize(max);
    for (Answer& a : out) a.live = topicLive(a.topic->id, ctx);
    return out;
}

std::vector<std::string> suggestedQuestions(const HelpContext& c, size_t max)
{
    std::vector<std::string> q;
    auto add = [&](const std::string& s) {
        if (std::find(q.begin(), q.end(), s) == q.end()) q.push_back(s);
    };
    const std::string& s = c.engineState;
    if (c.trainerOpen) {
        if (s == "refused") add(c.antiCheat.empty() ? "Why won't Paradox attach?" : "Why does anti-cheat stop Paradox?");
        if (s == "waiting") add("Why doesn't Paradox attach?");
        if (c.build == "not verified") add("What does not verified mean?");
        bool grey = false;
        for (const HelpCheat& ch : c.cheats) grey = grey || !ch.available;
        if (grey && s == "attached") add("Why is a cheat greyed out?");
        if (c.multiplayer == "plugin") add("Can I play with friends?");
        add("How do I change a hotkey?");
        add("How do I undo a cheat?");
    } else if (c.hasGame()) {
        if (!c.hasTrainer && !c.inGame) add("How do I get a trainer for this game?");
        if (!c.installed) add("Paradox does not find my game");
        add("How do I get started?");
    } else {
        add("How do I get started?");
        if (c.installedGames == 0) add("Paradox does not find my game");
    }
    add("Is Paradox safe to use?");
    add("What do switches and numbers do?");
    add("Can I play with friends?");
    if (q.size() > max) q.resize(max);
    return q;
}

std::vector<QuickStep> quickStart(const HelpContext& c)
{
    std::vector<QuickStep> steps;
    if (!c.trainerOpen || c.engineState != "attached") return steps;
    const HelpCheat* pick = nullptr;
    for (const HelpCheat& ch : c.cheats)
        if (ch.available && !ch.hotkey.empty() && (ch.control == "toggle" || ch.control == "button")) {
            pick = &ch;
            break;
        }
    if (!pick)
        for (const HelpCheat& ch : c.cheats)
            if (ch.available && !ch.hotkey.empty()) {
                pick = &ch;
                break;
            }
    if (pick) steps.push_back({"Press it in the game to use " + pick->name + ", or use the switch on its row.", pick->hotkey});
    else steps.push_back({"Turn a cheat on with the switch on its row, or type a number and press Enter.", ""});
    steps.push_back({"Switches stay on until you turn them off. Numbers are written once.", ""});
    steps.push_back({"Closing Paradox or the game turns every cheat off and restores the game's code.", ""});
    return steps;
}

}  // namespace paradox::app
