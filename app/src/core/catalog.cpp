#include "core/catalog.h"

#include <windows.h>

#include <cctype>
#include <fstream>
#include <sstream>

#include "paradox/json.h"

namespace paradox::app {
namespace {

bool iequals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

std::string str(const json::Value* v) { return v && v->isString() ? v->asString() : std::string(); }

std::optional<int64_t> positiveInt(const json::Value* v)
{
    if (!v || !v->isNumber() || v->numKind() != json::NumKind::Int || v->asInt64() <= 0) return std::nullopt;
    return v->asInt64();
}

int count(const json::Value* v)
{
    if (!v || !v->isNumber() || v->numKind() != json::NumKind::Int || v->asInt64() < 0 || v->asInt64() > 1000000) return 0;
    return static_cast<int>(v->asInt64());
}

bool parseStatus(const std::string& s, TrainerStatus& out)
{
    if (s == "ready") out = TrainerStatus::Ready;
    else if (s == "beta") out = TrainerStatus::Beta;
    else if (s == "legacy") out = TrainerStatus::Legacy;
    else if (s == "planned") out = TrainerStatus::Planned;
    else return false;
    return true;
}

}  // namespace

const char* trainerStatusName(TrainerStatus s)
{
    switch (s) {
    case TrainerStatus::Ready: return "ready";
    case TrainerStatus::Beta: return "beta";
    case TrainerStatus::Legacy: return "legacy";
    case TrainerStatus::Planned: return "planned";
    }
    return "?";
}

std::filesystem::path Catalog::contentRoot() const { return file.parent_path().parent_path(); }

std::filesystem::path Catalog::cheatFile(const CatalogEntry& e) const
{
    if (e.path.empty()) return {};
    const std::filesystem::path rel(std::u8string(reinterpret_cast<const char8_t*>(e.path.data()), e.path.size()));
    if (rel.is_absolute()) return rel;
    return (contentRoot() / rel).lexically_normal();
}

std::filesystem::path Catalog::pluginFile(const CatalogEntry& e) const
{
    if (e.plugin.empty()) return {};
    const std::filesystem::path rel(std::u8string(reinterpret_cast<const char8_t*>(e.plugin.data()), e.plugin.size()));
    if (rel.is_absolute()) return rel;
    return (contentRoot() / rel).lexically_normal();
}

const CatalogEntry* Catalog::find(std::string_view id) const
{
    for (const CatalogEntry& e : games)
        if (e.id == id) return &e;
    return nullptr;
}

const CatalogEntry* Catalog::findByProcess(std::string_view exeName) const
{
    for (const CatalogEntry& e : games)
        if (!e.process.empty() && iequals(e.process, exeName)) return &e;
    return nullptr;
}

bool parseCatalog(std::string_view text, Catalog& out, std::string* err)
{
    const std::filesystem::path file = out.file;
    out = Catalog{};
    out.file = file;
    json::Value doc;
    json::Error jerr;
    if (!json::parse(text, doc, jerr)) {
        if (err) *err = "not valid JSON: " + jerr.str();
        return false;
    }
    if (!doc.isObject()) {
        if (err) *err = "the catalog must be a JSON object";
        return false;
    }
    const json::Value* fmt = doc.find("format");
    if (!fmt || !fmt->isNumber() || fmt->numKind() != json::NumKind::Int || fmt->asInt64() != 1) {
        if (err) *err = "unsupported catalog format (this Paradox reads format 1)";
        return false;
    }
    out.format = 1;
    out.updated = str(doc.find("updated"));
    const json::Value* games = doc.find("games");
    if (!games || !games->isArray()) {
        if (err) *err = "the catalog has no games list";
        return false;
    }
    for (size_t i = 0; i < games->items().size(); ++i) {
        const json::Value& g = games->items()[i];
        const std::string where = "games[" + std::to_string(i) + "]";
        if (!g.isObject()) {
            out.warnings.push_back(where + ": not an object");
            continue;
        }
        CatalogEntry e;
        e.id = str(g.find("id"));
        e.name = str(g.find("name"));
        e.process = str(g.find("process"));
        if (e.id.empty() || e.name.empty()) {
            out.warnings.push_back(where + ": id and name are required");
            continue;
        }
        if (out.find(e.id)) {
            out.warnings.push_back(e.id + ": listed twice");
            continue;
        }
        if (const json::Value* st = g.find("stores"); st && st->isObject()) {
            e.steam = positiveInt(st->find("steam"));
            e.gog = positiveInt(st->find("gog"));
            e.epic = str(st->find("epic"));
        }
        if (const json::Value* t = g.find("trainer"); t && t->isObject()) {
            e.version = str(t->find("version"));
            e.updated = str(t->find("updated"));
            e.author = str(t->find("author"));
            e.multiplayer = str(t->find("multiplayer"));
            e.cheats = count(t->find("cheats"));
            e.categories = count(t->find("categories"));
        }
        e.path = str(g.find("path"));
        if (const json::Value* p = g.find("plugin"); p && p->isObject()) {
            e.plugin = str(p->find("file"));
            e.pluginKey = str(p->find("menu_key"));
            if (!e.plugin.empty() && e.pluginKey.empty()) e.pluginKey = "Insert";
        }
        const std::string status = str(g.find("status"));
        if (!parseStatus(status, e.status)) {
            out.warnings.push_back(e.id + ": unknown status \"" + status + "\"");
            continue;
        }
        const json::Value* hidden = g.find("hidden");
        e.hidden = hidden && hidden->isBool() && hidden->asBool();
        e.summary = str(g.find("summary"));
        if (const json::Value* names = g.find("cheat_names"); names && names->isArray())
            for (const json::Value& n : names->items())
                if (n.isString()) e.cheatNames.push_back(n.asString());
        out.games.push_back(std::move(e));
    }
    return true;
}

bool loadCatalog(const std::filesystem::path& file, Catalog& out, std::string* err)
{
    out = Catalog{};
    out.file = file;
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (err) *err = "cannot read " + file.filename().string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return parseCatalog(ss.str(), out, err);
}

std::filesystem::path defaultCatalogPath()
{
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return std::filesystem::path(L"games") / L"catalog.json";
    return std::filesystem::path(std::wstring(buf, n)).parent_path() / L"games" / L"catalog.json";
}

}  // namespace paradox::app
