// Paradox app: the built-in helper. Answers questions about using a trainer and checks the setup,
// using what the app knows right now (the selected game, the engine's state, signatures, hotkeys).
//
// Everything is local and deterministic: a small knowledge base of topics, a question matcher
// (words, synonyms, light stemming) whose ranking is pushed toward the topics that explain the
// problems the setup check finds, and short "for you right now" lines built from the live state.
// Nothing is sent anywhere.
//
//   HelpContext   a plain snapshot the window fills in (no engine or ImGui types)
//   diagnose      the setup check: findings with a severity and an action the window can run
//   ask           ranked answers to a question; empty question = suggestions only
//   quickStart    the three steps shown on a game page the first time its trainer attaches
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace paradox::app {

struct HelpCheat {
    std::string id, name;
    std::string control;          // toggle, number, slider, button, select
    std::string hotkey;           // active key text ("" = none)
    std::string hotkeyStatus;     // "registered", "keyboard hook", "invalid: ...", "off", ""
    bool available = true;
    std::string reason;           // why it is unavailable
    bool on = false;
};

struct HelpContext {
    // The game the help is about ("" name = none).
    std::string gameId, gameName, process;
    bool inCatalog = false, installed = false, hasTrainer = false;
    bool inGame = false;          // an in-game trainer: Paradox loads it, its menu is in the game
    std::string menuKey;          // the key that opens that menu ("Insert")
    std::string trainerStatus;    // ready, beta, legacy, planned ("" = not in the catalog)
    std::string multiplayer;      // plugin, local, blocked ("" = unknown)
    std::string installSource;    // "Steam", "Epic Games", "GOG", "Added by you", ""
    bool running = false;         // its process is running right now
    // Its trainer, when open.
    bool trainerOpen = false;
    std::string engineState;      // waiting, attached, refused, detached, bad file, stopped
    std::string engineMessage;
    std::string antiCheat;
    int fileErrors = 0;
    std::string build;            // verified, not verified, unknown
    std::string buildLabel;
    int signaturesOk = 0, signaturesTotal = 0;
    bool onlineBlocked = false;
    std::vector<HelpCheat> cheats;
    // App-wide.
    bool catalogLoaded = true;
    int libraryGames = 0, installedGames = 0;
    std::vector<std::string> runningGames;        // names of library games running now
    std::vector<std::string> detectionProblems;
    bool elevated = false;        // Paradox runs as administrator

    bool hasGame() const { return !gameName.empty(); }
};

enum class Severity : uint8_t { Ok, Info, Warn, Problem };
const char* severityName(Severity s);   // "ok", "info", "warn", "problem"

struct Finding {
    Severity severity = Severity::Info;
    std::string title;            // one line
    std::string detail;           // a sentence or two
    std::string topic;            // the help topic that explains it ("" = none)
    // What the button next to the finding does ("" = no button):
    //   play, attach, open_trainer, add_game, settings, updates, library, topic:<id>
    std::string action, actionLabel;
};
// Most severe first; an empty context still gets app-wide findings.
std::vector<Finding> diagnose(const HelpContext& ctx);

struct HelpTopic {
    std::string id, title;
    std::string summary;                  // one sentence
    std::vector<std::string> steps;       // the answer, one paragraph or step each
    std::vector<std::string> keywords;    // words and phrases a question may use
    std::vector<std::string> related;     // topic ids
};
const std::vector<HelpTopic>& helpTopics();
const HelpTopic* findTopic(const std::string& id);

struct Answer {
    const HelpTopic* topic = nullptr;
    double score = 0;
    std::string live;                     // "For Supreme Ruler 2030 right now: ..." ("" = none)
};
// Up to 'max' answers, best first. Matching words count; topics that explain a problem the setup
// check found rank higher when the question sounds like a problem ("doesn't work", "nothing
// happens"). An empty result means nothing matched.
std::vector<Answer> ask(const std::string& question, const HelpContext& ctx, size_t max = 3);
// The answer for one topic (a chip or a related link was clicked).
Answer answerFor(const std::string& topicId, const HelpContext& ctx);
// A line about the live state that applies to the topic ("" = nothing useful to add).
std::string topicLive(const std::string& topicId, const HelpContext& ctx);
// Questions worth offering as chips, most useful first (at most 'max').
std::vector<std::string> suggestedQuestions(const HelpContext& ctx, size_t max = 4);

// Words of a question after lower-casing, synonyms and stemming (exposed for the tests).
std::vector<std::string> normalizeWords(const std::string& text);

struct QuickStep {
    std::string text;
    std::string key;                      // a hotkey to show as a keycap ("" = none)
};
// The first-attach guide: how to turn a cheat on (with the first cheat that has a hotkey), what
// stays on, and how everything is turned off. Empty when the trainer is not attached.
std::vector<QuickStep> quickStart(const HelpContext& ctx);

}  // namespace paradox::app
