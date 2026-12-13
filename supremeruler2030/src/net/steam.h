// Thin wrapper over the game's already-initialised steam_api64.dll using the Steamworks *flat* API
// resolved with GetProcAddress (no Steamworks SDK headers needed). We never call SteamAPI_Init /
// RunCallbacks ourselves - the game owns Steam's lifetime and callback pump.
// ISteamNetworkingMessages sessions are accepted implicitly by sending to a peer, plus an explicit
// AcceptSessionWithUser for every peer we know, so no callback registration is required.
// Implementation: steam.cpp.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace sc::steam {
bool Init();                       // safe to call repeatedly; returns Ready()
bool Ready();
std::string LastError();

uint64_t    LocalId();
uint32_t    AppId();
std::string PersonaName();                      // local user
std::string FriendName(uint64_t steamId);       // persona name of any user we can see

// Lobbies (only meaningful if we know a lobby id - from the game or from a friend's game info)
int      LobbyMemberCount(uint64_t lobby);
uint64_t LobbyMember(uint64_t lobby, int index);
uint64_t LobbyOwner(uint64_t lobby);

struct FriendInGame {
    uint64_t    id;
    std::string name;
    uint64_t    lobby;   // 0 if none
    uint32_t    appId;
};
std::vector<FriendInGame> FriendsPlayingThisGame();   // immediate friends whose current game == AppId()

// Messaging (ISteamNetworkingMessages). Channels are ours to pick; the game's own traffic uses
// different channels (see docs/RE_NOTES.md). Messages are delivered whole (no fragmentation needed
// up to 512 KB).
enum SendFlags : int { Unreliable = 0, NoNagle = 1, Reliable = 8, ReliableNoNagle = 9 };
bool Send(uint64_t to, int channel, const void* data, size_t n, int flags = ReliableNoNagle);
struct Message {
    uint64_t             from;
    std::vector<uint8_t> data;
};
int  Receive(int channel, std::vector<Message>& out, int maxMessages = 64); // appends; returns count
void Accept(uint64_t peer);
void Close(uint64_t peer);
// Round-trip estimate from GetSessionConnectionInfo (ms), -1 if unknown.
int  PingMs(uint64_t peer);
}
