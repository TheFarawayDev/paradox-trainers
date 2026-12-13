// Steamworks flat API wrapper over the game's already-loaded steam_api64.dll (see steam.h).
// Every entry point is resolved with GetProcAddress from the module the game loaded; we never load
// another copy and never touch SteamAPI_Init / RunCallbacks / Shutdown.
#include "net/steam.h"
#include "core/core.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>

namespace sc::steam {
namespace {

// ---------------------------------------------------------------- Steamworks ABI mirrors
// Steam headers use #pragma pack(push, 8) on Windows; mirror only what we touch.
#pragma pack(push, 8)
struct alignas(8) NetIdentity {   // SteamNetworkingIdentity
    int32_t eType;
    int32_t cbSize;
    char    data[128];
};
static_assert(sizeof(NetIdentity) == 136, "SteamNetworkingIdentity must be 136 bytes");

struct NetMessage {               // SteamNetworkingMessage_t (prefix + fields we read)
    void*       pData;
    int32_t     cbSize;
    uint32_t    conn;
    NetIdentity identityPeer;
    int64_t     connUserData;
    int64_t     usecTimeReceived;
    int64_t     messageNumber;
    void*       pfnFreeData;
    void*       pfnRelease;
    int32_t     channel;
    int32_t     flags;
    int64_t     userData;
    uint16_t    idxLane;
};
static_assert(offsetof(NetMessage, pData) == 0, "m_pData offset");
static_assert(offsetof(NetMessage, cbSize) == 8, "m_cbSize offset");
static_assert(offsetof(NetMessage, identityPeer) == 16, "m_identityPeer offset");

// FriendGameInfo_t: CGameID m_gameID; uint32 m_unGameIP; uint16 m_usGamePort; uint16 m_usQueryPort;
// CSteamID m_steamIDLobby. We hand Steam an oversized zeroed buffer and read fields at fixed offsets.
struct FriendGameInfoView {
    uint64_t gameId;
    uint32_t gameIp;
    uint16_t gamePort;
    uint16_t queryPort;
    uint64_t lobby;
};
static_assert(offsetof(FriendGameInfoView, lobby) == 16, "m_steamIDLobby offset");
#pragma pack(pop)

constexpr int      kFriendFlagImmediate = 4;
constexpr int      kResultOK = 1;
constexpr int      kConnStateConnected = 3;
constexpr size_t   kMaxSendBytes = 512 * 1024;
constexpr int32_t  kMaxRecvBytes = 16 * 1024 * 1024;

// ---------------------------------------------------------------- flat API function pointers
using PFN_Accessor = void* (__cdecl*)();
using PFN_GetSteamID = uint64_t (__cdecl*)(void*);
using PFN_GetPersonaName = const char* (__cdecl*)(void*);
using PFN_GetFriendPersonaName = const char* (__cdecl*)(void*, uint64_t);
using PFN_GetFriendCount = int (__cdecl*)(void*, int);
using PFN_GetFriendByIndex = uint64_t (__cdecl*)(void*, int, int);
using PFN_GetFriendGamePlayed = bool (__cdecl*)(void*, uint64_t, void*);
using PFN_GetNumLobbyMembers = int (__cdecl*)(void*, uint64_t);
using PFN_GetLobbyMemberByIndex = uint64_t (__cdecl*)(void*, uint64_t, int);
using PFN_GetLobbyOwner = uint64_t (__cdecl*)(void*, uint64_t);
using PFN_GetAppID = uint32_t (__cdecl*)(void*);
using PFN_SendMessageToUser = int (__cdecl*)(void*, const NetIdentity*, const void*, uint32_t, int, int);
using PFN_ReceiveMessagesOnChannel = int (__cdecl*)(void*, int, NetMessage**, int);
using PFN_SessionOp = bool (__cdecl*)(void*, const NetIdentity*);
using PFN_GetSessionConnectionInfo = int (__cdecl*)(void*, const NetIdentity*, void*, void*);
using PFN_IdentityClear = void (__cdecl*)(NetIdentity*);
using PFN_IdentitySetSteamID64 = void (__cdecl*)(NetIdentity*, uint64_t);
using PFN_IdentityGetSteamID64 = uint64_t (__cdecl*)(const NetIdentity*);
using PFN_MessageRelease = void (__cdecl*)(NetMessage*);

struct Api {
    // interfaces
    void* user = nullptr;
    void* friends = nullptr;
    void* matchmaking = nullptr;
    void* utils = nullptr;
    void* messages = nullptr;
    // methods
    PFN_GetSteamID                getSteamId = nullptr;
    PFN_GetPersonaName            getPersonaName = nullptr;
    PFN_GetFriendPersonaName      getFriendPersonaName = nullptr;
    PFN_GetFriendCount            getFriendCount = nullptr;
    PFN_GetFriendByIndex          getFriendByIndex = nullptr;
    PFN_GetFriendGamePlayed       getFriendGamePlayed = nullptr;
    PFN_GetNumLobbyMembers        getNumLobbyMembers = nullptr;
    PFN_GetLobbyMemberByIndex     getLobbyMemberByIndex = nullptr;
    PFN_GetLobbyOwner             getLobbyOwner = nullptr;
    PFN_GetAppID                  getAppId = nullptr;
    PFN_SendMessageToUser         sendMessageToUser = nullptr;
    PFN_ReceiveMessagesOnChannel  receiveMessagesOnChannel = nullptr;
    PFN_SessionOp                 acceptSession = nullptr;
    PFN_SessionOp                 closeSession = nullptr;
    PFN_GetSessionConnectionInfo  getSessionConnectionInfo = nullptr;
    PFN_IdentityClear             identityClear = nullptr;
    PFN_IdentitySetSteamID64      identitySetSteamId64 = nullptr;
    PFN_IdentityGetSteamID64      identityGetSteamId64 = nullptr;
    PFN_MessageRelease            messageRelease = nullptr;
};

std::mutex        g_initMutex;   // guards g_api writes and g_error
Api               g_api;         // written once under g_initMutex before g_ready flips to true
std::atomic<bool> g_ready{false};
std::string       g_error = "Steam not initialised";

template <class T>
bool Resolve(HMODULE mod, const char* name, T& out, std::string& missing) {
    out = reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(mod, name)));
    if (!out) {
        if (!missing.empty()) missing += ", ";
        missing += name;
        return false;
    }
    return true;
}

bool MakeIdentity(uint64_t steamId, NetIdentity& id) {
    if (!steamId || !g_api.identityClear || !g_api.identitySetSteamId64) return false;
    std::memset(&id, 0, sizeof id);
    g_api.identityClear(&id);
    g_api.identitySetSteamId64(&id, steamId);
    return true;
}

void SetError(std::string err) {
    if (err != g_error) SC_WARN("steam", "%s", err.c_str());
    g_error = std::move(err);
}
} // namespace

bool Init() {
    if (g_ready.load(std::memory_order_acquire)) return true;
    std::lock_guard<std::mutex> lock(g_initMutex);
    if (g_ready.load(std::memory_order_relaxed)) return true;

    HMODULE mod = GetModuleHandleW(L"steam_api64.dll");
    if (!mod) {
        SetError("steam_api64.dll is not loaded in the game process");
        return false;
    }

    Api api;
    std::string missing;
    PFN_Accessor accUser = nullptr, accFriends = nullptr, accMatchmaking = nullptr, accUtils = nullptr,
                 accMessages = nullptr;
    Resolve(mod, "SteamAPI_SteamUser_v023", accUser, missing);
    Resolve(mod, "SteamAPI_SteamFriends_v018", accFriends, missing);
    Resolve(mod, "SteamAPI_SteamMatchmaking_v009", accMatchmaking, missing);
    Resolve(mod, "SteamAPI_SteamUtils_v010", accUtils, missing);
    Resolve(mod, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002", accMessages, missing);
    Resolve(mod, "SteamAPI_ISteamUser_GetSteamID", api.getSteamId, missing);
    Resolve(mod, "SteamAPI_ISteamFriends_GetPersonaName", api.getPersonaName, missing);
    Resolve(mod, "SteamAPI_ISteamFriends_GetFriendPersonaName", api.getFriendPersonaName, missing);
    Resolve(mod, "SteamAPI_ISteamFriends_GetFriendCount", api.getFriendCount, missing);
    Resolve(mod, "SteamAPI_ISteamFriends_GetFriendByIndex", api.getFriendByIndex, missing);
    Resolve(mod, "SteamAPI_ISteamFriends_GetFriendGamePlayed", api.getFriendGamePlayed, missing);
    Resolve(mod, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers", api.getNumLobbyMembers, missing);
    Resolve(mod, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex", api.getLobbyMemberByIndex, missing);
    Resolve(mod, "SteamAPI_ISteamMatchmaking_GetLobbyOwner", api.getLobbyOwner, missing);
    Resolve(mod, "SteamAPI_ISteamUtils_GetAppID", api.getAppId, missing);
    Resolve(mod, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser", api.sendMessageToUser, missing);
    Resolve(mod, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel", api.receiveMessagesOnChannel, missing);
    Resolve(mod, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", api.acceptSession, missing);
    Resolve(mod, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser", api.closeSession, missing);
    Resolve(mod, "SteamAPI_ISteamNetworkingMessages_GetSessionConnectionInfo", api.getSessionConnectionInfo, missing);
    Resolve(mod, "SteamAPI_SteamNetworkingIdentity_Clear", api.identityClear, missing);
    Resolve(mod, "SteamAPI_SteamNetworkingIdentity_SetSteamID64", api.identitySetSteamId64, missing);
    Resolve(mod, "SteamAPI_SteamNetworkingIdentity_GetSteamID64", api.identityGetSteamId64, missing);
    Resolve(mod, "SteamAPI_SteamNetworkingMessage_t_Release", api.messageRelease, missing);
    if (!missing.empty()) {
        SetError("steam_api64.dll is missing exports: " + missing);
        return false;
    }

    api.user = accUser();
    api.friends = accFriends();
    api.matchmaking = accMatchmaking();
    api.utils = accUtils();
    api.messages = accMessages();
    if (!api.user || !api.friends || !api.matchmaking || !api.utils || !api.messages) {
        SetError("Steam interfaces are not available yet (the game has not initialised Steam)");
        return false;
    }
    if (api.getSteamId(api.user) == 0) {
        SetError("Steam user is not logged on");
        return false;
    }

    g_api = api;
    g_error.clear();
    g_ready.store(true, std::memory_order_release);
    SC_INFO("steam", "Steam ready: app %u, user %llu", api.getAppId(api.utils),
            (unsigned long long)api.getSteamId(api.user));
    return true;
}

bool Ready() { return g_ready.load(std::memory_order_acquire); }

std::string LastError() {
    std::lock_guard<std::mutex> lock(g_initMutex);
    return g_error;
}

uint64_t LocalId() {
    if (!Ready()) return 0;
    return g_api.getSteamId(g_api.user);
}

uint32_t AppId() {
    if (!Ready()) return 0;
    return g_api.getAppId(g_api.utils);
}

std::string PersonaName() {
    if (!Ready()) return {};
    const char* s = g_api.getPersonaName(g_api.friends);
    return s ? std::string(s) : std::string();
}

std::string FriendName(uint64_t steamId) {
    if (!Ready() || !steamId) return {};
    if (steamId == LocalId()) return PersonaName();
    const char* s = g_api.getFriendPersonaName(g_api.friends, steamId);
    // Steam returns "" or "[unknown]" for users it has no data on yet.
    if (!s || !*s || std::strcmp(s, "[unknown]") == 0) return {};
    return std::string(s);
}

int LobbyMemberCount(uint64_t lobby) {
    if (!Ready() || !lobby) return 0;
    return std::max(0, g_api.getNumLobbyMembers(g_api.matchmaking, lobby));
}

uint64_t LobbyMember(uint64_t lobby, int index) {
    if (!Ready() || !lobby || index < 0) return 0;
    return g_api.getLobbyMemberByIndex(g_api.matchmaking, lobby, index);
}

uint64_t LobbyOwner(uint64_t lobby) {
    if (!Ready() || !lobby) return 0;
    return g_api.getLobbyOwner(g_api.matchmaking, lobby);
}

std::vector<FriendInGame> FriendsPlayingThisGame() {
    std::vector<FriendInGame> out;
    if (!Ready()) return out;
    const uint32_t app = AppId();
    const int count = std::clamp(g_api.getFriendCount(g_api.friends, kFriendFlagImmediate), 0, 4000);
    for (int i = 0; i < count; ++i) {
        const uint64_t id = g_api.getFriendByIndex(g_api.friends, i, kFriendFlagImmediate);
        if (!id) continue;
        alignas(8) uint8_t buf[64] = {};   // larger than FriendGameInfo_t on purpose
        if (!g_api.getFriendGamePlayed(g_api.friends, id, buf)) continue;
        FriendGameInfoView info;
        std::memcpy(&info, buf, sizeof info);
        const uint32_t friendApp = (uint32_t)(info.gameId & 0xFFFFFFull);
        if (friendApp != app) continue;
        FriendInGame f;
        f.id = id;
        f.name = FriendName(id);
        f.lobby = info.lobby;
        f.appId = friendApp;
        out.push_back(std::move(f));
    }
    return out;
}

bool Send(uint64_t to, int channel, const void* data, size_t n, int flags) {
    if (!Ready() || !to || (!data && n) || n > kMaxSendBytes) return false;
    NetIdentity id;
    if (!MakeIdentity(to, id)) return false;
    const int r = g_api.sendMessageToUser(g_api.messages, &id, data, (uint32_t)n, flags, channel);
    return r == kResultOK;
}

int Receive(int channel, std::vector<Message>& out, int maxMessages) {
    if (!Ready() || maxMessages <= 0) return 0;
    int total = 0;
    NetMessage* batch[64];
    while (total < maxMessages) {
        const int want = std::min(maxMessages - total, (int)std::size(batch));
        const int got = g_api.receiveMessagesOnChannel(g_api.messages, channel, batch, want);
        if (got <= 0) break;
        for (int i = 0; i < got && i < want; ++i) {
            NetMessage* m = batch[i];
            if (!m) continue;
            if (m->pData && m->cbSize > 0 && m->cbSize <= kMaxRecvBytes) {
                Message msg;
                msg.from = g_api.identityGetSteamId64(&m->identityPeer);
                const auto* p = static_cast<const uint8_t*>(m->pData);
                msg.data.assign(p, p + m->cbSize);
                out.push_back(std::move(msg));
                ++total;
            }
            g_api.messageRelease(m);
        }
        if (got < want) break;
    }
    return total;
}

void Accept(uint64_t peer) {
    if (!Ready()) return;
    NetIdentity id;
    if (MakeIdentity(peer, id)) g_api.acceptSession(g_api.messages, &id);
}

void Close(uint64_t peer) {
    if (!Ready()) return;
    NetIdentity id;
    if (MakeIdentity(peer, id)) g_api.closeSession(g_api.messages, &id);
}

int PingMs(uint64_t peer) {
    if (!Ready()) return -1;
    NetIdentity id;
    if (!MakeIdentity(peer, id)) return -1;
    // SteamNetConnectionRealTimeStatus_t { int m_eState; int m_nPing; ... } - oversized zeroed buffer.
    alignas(8) uint8_t status[512] = {};
    const int state = g_api.getSessionConnectionInfo(g_api.messages, &id, nullptr, status);
    if (state != kConnStateConnected) return -1;
    int32_t ping = -1;
    std::memcpy(&ping, status + 4, sizeof ping);
    return ping >= 0 ? ping : -1;
}
} // namespace sc::steam
