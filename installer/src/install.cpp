#include "install.h"

#include <windows.h>

#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <set>

namespace paradox::setup {

namespace fs = std::filesystem;

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

namespace {

fs::path KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    return out;
}

// The payload's "a/b.txt" under 'dir'.
fs::path Under(const fs::path& dir, const std::string& rel)
{
    std::wstring w = Widen(rel);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    return dir / w;
}

std::wstring Lower(std::wstring s)
{
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

bool IsProgram(const std::string& rel)
{
    const std::wstring ext = Lower(fs::path(Widen(rel)).extension().wstring());
    return ext == L".exe" || ext == L".dll";
}

// True when the file exists and a running program holds it open.
bool IsLocked(const fs::path& file)
{
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    const DWORD e = GetLastError();
    return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION || e == ERROR_USER_MAPPED_FILE;
}

Outcome InUse(const fs::path& file)
{
    Outcome o;
    o.inUse = true;
    o.file = file;
    o.message = L"Close any game that has a trainer loaded, then try again.";
    return o;
}

// A program that runs (or a trainer a game has loaded) cannot be overwritten, but Windows lets its
// file be renamed: the program goes on with the renamed file and the new one takes the name.
// False when something holds the file in a way that rules that out too.
bool CanMoveAside(const fs::path& file)
{
    const HANDLE h = CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

constexpr wchar_t kAsideSuffix[] = L".old";

// Deletes the renamed files an earlier update left next to 'file'. Returns one that is still in
// use, or an empty path.
fs::path CleanAside(const fs::path& file)
{
    fs::path busy;
    const std::wstring prefix = Lower(file.filename().wstring() + kAsideSuffix);
    std::error_code ec;
    std::vector<fs::path> found;
    for (fs::directory_iterator it(file.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::wstring name = Lower(it->path().filename().wstring());
        // ".old" or ".old" and a number, nothing else.
        if (name.rfind(prefix, 0) == 0 && name.find_first_not_of(L"0123456789", prefix.size()) == std::wstring::npos) found.push_back(it->path());
    }
    for (const fs::path& f : found) {
        if (!DeleteFileW(f.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) busy = f;
    }
    return busy;
}

// Gives 'file' another name in its folder; the new name, or an empty path.
fs::path MoveAside(const fs::path& file)
{
    for (int i = 0; i < 50; ++i) {
        fs::path aside = file;
        aside += kAsideSuffix;
        if (i > 0) aside += std::to_wstring(i);
        if (MoveFileExW(file.c_str(), aside.c_str(), 0)) return aside;
        const DWORD e = GetLastError();
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) break;
    }
    return {};
}

Outcome Failed(const std::wstring& what, DWORD error)
{
    Outcome o;
    o.message = what + L" (Windows error " + std::to_wstring(error) + L").";
    return o;
}

// Writes next to the file first and swaps it in, so a failed write leaves the old file whole. A
// program that is running makes way under another name.
DWORD WriteWhole(const fs::path& file, const std::vector<uint8_t>& data, bool program)
{
    fs::path tmp = file;
    tmp += L".new";
    const HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    size_t at = 0;
    DWORD error = ERROR_SUCCESS;
    while (at < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(data.size() - at, 1u << 20));
        DWORD wrote = 0;
        if (!WriteFile(h, data.data() + at, chunk, &wrote, nullptr) || wrote != chunk) {
            error = GetLastError();
            if (error == ERROR_SUCCESS) error = ERROR_WRITE_FAULT;
            break;
        }
        at += chunk;
    }
    CloseHandle(h);
    if (error == ERROR_SUCCESS && !MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = GetLastError();
        const fs::path aside = program ? MoveAside(file) : fs::path();
        if (!aside.empty()) {
            if (MoveFileExW(tmp.c_str(), file.c_str(), 0)) error = ERROR_SUCCESS;
            else MoveFileExW(aside.c_str(), file.c_str(), 0);   // put back
        }
    }
    if (error != ERROR_SUCCESS) DeleteFileW(tmp.c_str());
    return error;
}

std::vector<std::string> ReadManifest(const fs::path& dir)
{
    std::vector<std::string> out;
    std::ifstream in(dir / kManifestName, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (SafeRelPath(line)) out.push_back(line);
    }
    return out;
}

bool WriteManifest(const fs::path& dir, const std::vector<PackFile>& files, const std::vector<std::string>& kept)
{
    std::string text;
    for (const PackFile& f : files) text += f.path + "\n";
    for (const std::string& k : kept) text += k + "\n";
    const std::vector<uint8_t> bytes(text.begin(), text.end());
    return WriteWhole(dir / kManifestName, bytes, false) == ERROR_SUCCESS;
}

// Removes the folders the listed files sat in when they are empty now, deepest first. A folder
// with anything else in it stays (RemoveDirectory refuses it).
void PruneFolders(const fs::path& dir, const std::vector<std::string>& files)
{
    std::set<std::string> folders;
    for (const std::string& f : files) {
        size_t cut = f.rfind('/');
        while (cut != std::string::npos) {
            folders.insert(f.substr(0, cut));
            cut = cut == 0 ? std::string::npos : f.rfind('/', cut - 1);
        }
    }
    std::vector<std::string> order(folders.begin(), folders.end());
    std::sort(order.begin(), order.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const std::string& f : order) RemoveDirectoryW(Under(dir, f).c_str());
}

bool SamePath(const fs::path& a, const fs::path& b)
{
    return Lower(a.lexically_normal().wstring()) == Lower(b.lexically_normal().wstring());
}

// Removes our shortcut from 'folder' when it points at the app in 'dir'.
void RemoveShortcut(const fs::path& folder, const fs::path& dir)
{
    if (folder.empty()) return;
    const fs::path lnk = folder / kShortcutName;
    std::error_code ec;
    if (!fs::exists(lnk, ec)) return;
    if (SamePath(ShortcutTarget(lnk), dir / kAppExe)) DeleteFileW(lnk.c_str());
}

void SetString(HKEY key, const wchar_t* name, const std::wstring& value)
{
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

void SetNumber(HKEY key, const wchar_t* name, DWORD value)
{
    RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

std::wstring GetString(HKEY key, const wchar_t* name)
{
    wchar_t buf[2048];
    DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) != ERROR_SUCCESS || type != REG_SZ) return {};
    buf[size / sizeof(wchar_t)] = L'\0';
    return buf;
}

void RegisterApp(const std::wstring& keyPath, const InstallOptions& o, uint64_t bytes)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    const std::wstring un = L"\"" + (o.dir / kUninstallExe).wstring() + L"\"";
    SetString(key, L"DisplayName", L"Paradox");
    SetString(key, L"DisplayVersion", o.version);
    SetString(key, L"Publisher", L"thefarawaydev");
    SetString(key, L"InstallLocation", o.dir.wstring());
    SetString(key, L"DisplayIcon", (o.dir / kAppExe).wstring());
    SetString(key, L"UninstallString", un);
    SetString(key, L"QuietUninstallString", un + L" /S");
    SetNumber(key, L"NoModify", 1);
    SetNumber(key, L"NoRepair", 1);
    SetNumber(key, L"EstimatedSize", static_cast<DWORD>(bytes / 1024));
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t date[16];
    swprintf_s(date, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
    SetString(key, L"InstallDate", date);
    RegCloseKey(key);
}

}  // namespace

Places RealPlaces()
{
    Places p;
    p.startMenu = KnownFolder(FOLDERID_Programs);
    p.desktop = KnownFolder(FOLDERID_Desktop);
    p.uninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Paradox";
    p.runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    return p;
}

fs::path DefaultDir()
{
    fs::path local = KnownFolder(FOLDERID_LocalAppData);
    if (local.empty()) local = fs::temp_directory_path();
    return local / L"Programs" / L"Paradox";
}

bool HasInstall(const fs::path& dir)
{
    std::error_code ec;
    return !dir.empty() && fs::is_regular_file(dir / kManifestName, ec);
}

fs::path DirForPick(const fs::path& picked)
{
    std::error_code ec;
    if (picked.empty()) return DefaultDir();
    if (!fs::exists(picked, ec) || HasInstall(picked)) return picked;
    if (Lower(picked.filename().wstring()) == L"paradox") return picked;
    if (fs::is_directory(picked, ec) && fs::is_empty(picked, ec) && picked.has_filename()) return picked;
    return picked / L"Paradox";
}

std::optional<Installed> FindInstalled(const Places& places)
{
    if (places.uninstallKey.empty()) return std::nullopt;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, places.uninstallKey.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return std::nullopt;
    Installed in;
    in.dir = GetString(key, L"InstallLocation");
    in.version = GetString(key, L"DisplayVersion");
    RegCloseKey(key);
    if (!HasInstall(in.dir)) return std::nullopt;
    return in;
}

Outcome Install(const std::vector<PackFile>& files, const InstallOptions& o, const Places& places, const Progress& progress)
{
    if (files.empty()) return Failed(L"The installer holds no files", ERROR_INVALID_DATA);
    if (o.dir.empty() || !o.dir.is_absolute()) return Failed(L"The install folder is not a full path", ERROR_BAD_PATHNAME);
    std::error_code ec;
    fs::create_directories(o.dir, ec);
    if (ec) return Failed(L"Could not create " + o.dir.wstring(), static_cast<DWORD>(ec.value()));

    // A program that is held open in a way that keeps it from being replaced: find that out
    // before anything is written. One that merely runs is moved aside.
    for (const PackFile& f : files) {
        if (!IsProgram(f.path)) continue;
        const fs::path target = Under(o.dir, f.path);
        CleanAside(target);
        if (IsLocked(target) && !CanMoveAside(target)) return InUse(target);
    }

    const std::vector<std::string> before = ReadManifest(o.dir);
    uint64_t total = 0, done = 0;
    for (const PackFile& f : files) total += f.data.size();
    for (const PackFile& f : files) {
        if (progress) progress(done, total, f.path);
        const fs::path target = Under(o.dir, f.path);
        fs::create_directories(target.parent_path(), ec);
        const DWORD error = WriteWhole(target, f.data, IsProgram(f.path));
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_USER_MAPPED_FILE || (error == ERROR_ACCESS_DENIED && IsProgram(f.path))) return InUse(target);
        if (error != ERROR_SUCCESS) return Failed(L"Could not write " + target.wstring(), error);
        done += f.data.size();
    }
    if (progress) progress(done, total, std::string());

    // Files of the version before this one that this one no longer has.
    std::set<std::string> now;
    for (const PackFile& f : files) now.insert(f.path);
    std::vector<std::string> gone, kept;
    for (const std::string& old : before) {
        if (now.count(old)) continue;
        const fs::path target = Under(o.dir, old);
        // A trainer that was dropped can still be loaded in a game: it stays on the list, so a
        // later update takes it away.
        if (!DeleteFileW(target.c_str()) && IsLocked(target)) kept.push_back(old);
        else gone.push_back(old);
    }
    PruneFolders(o.dir, gone);
    if (!WriteManifest(o.dir, files, kept)) return Failed(L"Could not write the list of installed files", GetLastError());

    const fs::path exe = o.dir / kAppExe;
    if (!places.startMenu.empty()) {
        if (o.startMenu) CreateShortcut(places.startMenu / kShortcutName, exe, o.dir, L"Trainers for your PC games");
        else RemoveShortcut(places.startMenu, o.dir);
    }
    if (!places.desktop.empty()) {
        if (o.desktop) CreateShortcut(places.desktop / kShortcutName, exe, o.dir, L"Trainers for your PC games");
        else RemoveShortcut(places.desktop, o.dir);
    }
    if (!places.uninstallKey.empty()) RegisterApp(places.uninstallKey, o, total);

    Outcome out;
    out.ok = true;
    return out;
}

Outcome Uninstall(const fs::path& dir, const Places& places)
{
    if (!HasInstall(dir)) {
        Outcome o;
        o.message = L"There is no Paradox install in " + dir.wstring() + L".";
        return o;
    }
    const std::vector<std::string> files = ReadManifest(dir);
    for (const std::string& f : files) {
        if (!IsProgram(f)) continue;
        if (const fs::path busy = CleanAside(Under(dir, f)); !busy.empty()) return InUse(busy);
        if (IsLocked(Under(dir, f))) return InUse(Under(dir, f));
    }
    for (const std::string& f : files) {
        const fs::path target = Under(dir, f);
        if (!DeleteFileW(target.c_str())) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
            if (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED) return InUse(target);
            return Failed(L"Could not remove " + target.wstring(), error);
        }
    }
    DeleteFileW((dir / kManifestName).c_str());
    PruneFolders(dir, files);
    RemoveDirectoryW(dir.c_str());   // only when nothing else is in it

    RemoveShortcut(places.startMenu, dir);
    RemoveShortcut(places.desktop, dir);
    if (!places.uninstallKey.empty()) RegDeleteKeyW(HKEY_CURRENT_USER, places.uninstallKey.c_str());
    if (!places.runKey.empty()) {
        // The app's own "start with Windows" entry, when it points at this install.
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, places.runKey.c_str(), 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
            const std::wstring value = Lower(GetString(key, L"Paradox"));
            if (!value.empty() && value.find(Lower((dir / kAppExe).wstring())) != std::wstring::npos) RegDeleteValueW(key, L"Paradox");
            RegCloseKey(key);
        }
    }
    Outcome out;
    out.ok = true;
    return out;
}

// System.AppUserModel.ID, written out so no extra library is needed for it.
static const PROPERTYKEY kKeyAppUserModelId = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

bool CreateShortcut(const fs::path& lnk, const fs::path& target, const fs::path& workDir, const std::wstring& description)
{
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workDir.c_str());
    link->SetDescription(description.c_str());
    link->SetIconLocation(target.c_str(), 0);
    // The app's identity, so the shortcut can be pinned and the running window joins the pin.
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props)))) {
        PROPVARIANT id;
        PropVariantInit(&id);
        const size_t bytes = (std::wcslen(kAppUserModelId) + 1) * sizeof(wchar_t);
        if (auto* text = static_cast<wchar_t*>(CoTaskMemAlloc(bytes))) {
            std::memcpy(text, kAppUserModelId, bytes);
            id.vt = VT_LPWSTR;
            id.pwszVal = text;
            if (SUCCEEDED(props->SetValue(kKeyAppUserModelId, id))) props->Commit();
            PropVariantClear(&id);
        }
        props->Release();
    }
    IPersistFile* file = nullptr;
    bool ok = false;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        std::error_code ec;
        fs::create_directories(lnk.parent_path(), ec);
        ok = SUCCEEDED(file->Save(lnk.c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}

fs::path ShortcutTarget(const fs::path& lnk)
{
    fs::path out;
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return out;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ))) {
            wchar_t path[MAX_PATH * 2] = {};
            if (SUCCEEDED(link->GetPath(path, static_cast<int>(std::size(path)), nullptr, SLGP_RAWPATH))) out = path;
        }
        file->Release();
    }
    link->Release();
    return out;
}

std::wstring ShortcutAppId(const fs::path& lnk)
{
    std::wstring out;
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return out;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ)) && SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&props)))) {
            PROPVARIANT id;
            PropVariantInit(&id);
            if (SUCCEEDED(props->GetValue(kKeyAppUserModelId, &id)) && id.vt == VT_LPWSTR && id.pwszVal) out = id.pwszVal;
            PropVariantClear(&id);
            props->Release();
        }
        file->Release();
    }
    link->Release();
    return out;
}

}  // namespace paradox::setup
