// Steam integration through the flat Steamworks API (steam_api.dll, AppID 480 "Spacewar").
//
//  * Hosting: while the game runs a server there is a public lobby for it. Friends see "Join game".
//  * Finding: the owners of all lobbies are given to net.cpp, so their games appear in the
//    game's own Join Game list.
//  * Transport: ISteamNetworkingMessages (Valve relay, no port forwarding).
//
// Everything is resolved at run time; when Steam or a function is missing the mod logs it
// and the game keeps working without Steam.
#include "steam.h"

#include <winsock2.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../common/util.h"
#include "engine.h"
#include "net.h"
#include "version.h"

namespace steam {
namespace {

using u64 = unsigned long long;
using HSteamPipe = int;

#pragma pack(push, 8)
struct CallbackMsg {
    int user;
    int callback;
    unsigned char* param;
    int paramSize;
};
struct NetIdentity {
    int type;  // 16 = SteamID
    int size;
    union {
        u64 steamId64;
        char raw[128];
    };
};
#pragma pack(pop)

// Flat API (all __cdecl).
#define STEAM_FN(ret, name, ...) using name##_t = ret(__cdecl*)(__VA_ARGS__); name##_t name = nullptr;
struct Api {
    STEAM_FN(int, SteamAPI_InitFlat, char*)
    STEAM_FN(bool, SteamAPI_InitSafe)
    STEAM_FN(bool, SteamAPI_Init)
    STEAM_FN(void, SteamAPI_Shutdown)
    STEAM_FN(void, SteamAPI_ManualDispatch_Init)
    STEAM_FN(HSteamPipe, SteamAPI_GetHSteamPipe)
    STEAM_FN(void, SteamAPI_ManualDispatch_RunFrame, HSteamPipe)
    STEAM_FN(bool, SteamAPI_ManualDispatch_GetNextCallback, HSteamPipe, CallbackMsg*)
    STEAM_FN(void, SteamAPI_ManualDispatch_FreeLastCallback, HSteamPipe)
    STEAM_FN(bool, SteamAPI_ManualDispatch_GetAPICallResult, HSteamPipe, u64, void*, int, int, bool*)
    // Interfaces
    STEAM_FN(void*, Matchmaking)
    STEAM_FN(void*, Friends)
    STEAM_FN(void*, User)
    STEAM_FN(void*, NetMessages)
    // ISteamMatchmaking
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_CreateLobby, void*, int, int)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_JoinLobby, void*, u64)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_LeaveLobby, void*, u64)
    STEAM_FN(bool, SteamAPI_ISteamMatchmaking_SetLobbyData, void*, u64, const char*, const char*)
    STEAM_FN(const char*, SteamAPI_ISteamMatchmaking_GetLobbyData, void*, u64, const char*)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyOwner, void*, u64)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_RequestLobbyList, void*)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter, void*, const char*, const char*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter, void*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter, void*, int)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyByIndex, void*, int)
    STEAM_FN(bool, SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit, void*, u64, int)
    // ISteamFriends / ISteamUser
    STEAM_FN(bool, SteamAPI_ISteamFriends_SetRichPresence, void*, const char*, const char*)
    STEAM_FN(void, SteamAPI_ISteamFriends_ClearRichPresence, void*)
    STEAM_FN(const char*, SteamAPI_ISteamFriends_GetFriendPersonaName, void*, u64)
    STEAM_FN(u64, SteamAPI_ISteamUser_GetSteamID, void*)
    // ISteamNetworkingMessages
    STEAM_FN(int, SteamAPI_ISteamNetworkingMessages_SendMessageToUser, void*, const NetIdentity*, const void*,
             unsigned, int, int)
    STEAM_FN(int, SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel, void*, int, void**, int)
    STEAM_FN(bool, SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser, void*, const NetIdentity*)
    STEAM_FN(void, SteamAPI_SteamNetworkingMessage_t_Release, void*)
};
#undef STEAM_FN

// Callback ids.
constexpr int kGameLobbyJoinRequested = 333;
constexpr int kGameRichPresenceJoinRequested = 337;
constexpr int kLobbyEnter = 504;
constexpr int kLobbyMatchList = 510;
constexpr int kLobbyCreated = 513;
constexpr int kApiCallCompleted = 703;
constexpr int kNetSessionRequest = 1251;
constexpr int kNetSessionFailed = 1252;

constexpr int kLobbyPublic = 2;
constexpr int kDistanceWorldwide = 3;
constexpr int kSendUnreliableNoNagle = 1;
constexpr int kSendAutoRestart = 32;
constexpr int kChannel = 0;
constexpr int kLobbyMembers = 32;
const char kGameTag[] = "swat4online";
const char kProto[] = "1";

HMODULE g_dll = nullptr;
std::wstring g_dllDir;
std::string g_title;
Api g_api;
void* g_mm = nullptr;
void* g_friends = nullptr;
void* g_user = nullptr;
void* g_nm = nullptr;
HSteamPipe g_pipe = 0;
u64 g_self = 0;
std::atomic<bool> g_ready{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_refreshWanted{true};
HANDLE g_thread = nullptr;

// Lobby state (worker thread only).
u64 g_hostLobby = 0;        // lobby we own while hosting
u64 g_invitedTo = 0;        // lobby of an accepted invitation
u64 g_invitedBy = 0;        // its host, kept in the list even when the search misses it
u64 g_pendingCreate = 0, g_pendingList = 0;
int g_notHostingStreak = 0;
DWORD g_lastHostCheck = 0, g_lastList = 0;

std::mutex g_noticeLock;
std::wstring g_notice;
DWORD g_noticeAt = 0;

void SetNotice(const std::wstring& text) {
    std::lock_guard<std::mutex> lock(g_noticeLock);
    g_notice = text;
    g_noticeAt = GetTickCount();
}

template <typename T>
bool Resolve(T* fn, const char* name) {
    *fn = reinterpret_cast<T>(GetProcAddress(g_dll, name));
    return *fn != nullptr;
}

template <typename T>
bool ResolveAny(T* fn, std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (Resolve(fn, n)) return true;
    return false;
}

bool LoadApi() {
    g_dll = LoadLibraryW((g_dllDir + L"\\steam_api.dll").c_str());
    if (!g_dll) {
        util::Log(L"mod", "steam: steam_api.dll niet gevonden, Steam-functies uit");
        return false;
    }
    Api& a = g_api;
    Resolve(&a.SteamAPI_InitFlat, "SteamAPI_InitFlat");
    Resolve(&a.SteamAPI_InitSafe, "SteamAPI_InitSafe");
    Resolve(&a.SteamAPI_Init, "SteamAPI_Init");
    bool ok = Resolve(&a.SteamAPI_Shutdown, "SteamAPI_Shutdown");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_Init, "SteamAPI_ManualDispatch_Init");
    ok &= Resolve(&a.SteamAPI_GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_RunFrame, "SteamAPI_ManualDispatch_RunFrame");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_GetNextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_FreeLastCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_GetAPICallResult, "SteamAPI_ManualDispatch_GetAPICallResult");
    ok &= ResolveAny(&a.Matchmaking, {"SteamAPI_SteamMatchmaking_v009"});
    ok &= ResolveAny(&a.Friends, {"SteamAPI_SteamFriends_v018", "SteamAPI_SteamFriends_v017"});
    ok &= ResolveAny(&a.User, {"SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022", "SteamAPI_SteamUser_v021",
                               "SteamAPI_SteamUser_v020"});
    ok &= ResolveAny(&a.NetMessages, {"SteamAPI_SteamNetworkingMessages_SteamAPI_v002"});
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_CreateLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_JoinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_LeaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_SetLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_RequestLobbyList, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit, "SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_ClearRichPresence, "SteamAPI_ISteamFriends_ClearRichPresence");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    ok &= Resolve(&a.SteamAPI_ISteamUser_GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_SendMessageToUser,
                  "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel,
                  "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser,
                  "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    ok &= Resolve(&a.SteamAPI_SteamNetworkingMessage_t_Release, "SteamAPI_SteamNetworkingMessage_t_Release");
    if (!ok || (!a.SteamAPI_InitFlat && !a.SteamAPI_InitSafe && !a.SteamAPI_Init)) {
        util::Log(L"mod", "steam: steam_api.dll is te oud (SDK 1.51 of nieuwer nodig), Steam-functies uit");
        return false;
    }
    return true;
}

bool InitSteam() {
    bool ok = false;
    if (g_api.SteamAPI_InitFlat) {
        char err[1024] = {};
        int r = g_api.SteamAPI_InitFlat(err);
        ok = r == 0;
        if (!ok) util::Log(L"mod", std::string("steam: init mislukt: ") + err);
    } else if (g_api.SteamAPI_InitSafe) {
        ok = g_api.SteamAPI_InitSafe();
    } else {
        ok = g_api.SteamAPI_Init();
    }
    if (!ok) {
        util::Log(L"mod", "steam: Steam draait niet of is niet ingelogd, Steam-functies uit");
        return false;
    }
    g_api.SteamAPI_ManualDispatch_Init();
    g_pipe = g_api.SteamAPI_GetHSteamPipe();
    g_mm = g_api.Matchmaking();
    g_friends = g_api.Friends();
    g_user = g_api.User();
    g_nm = g_api.NetMessages();
    if (!g_mm || !g_friends || !g_user || !g_nm) {
        util::Log(L"mod", "steam: interfaces niet beschikbaar");
        return false;
    }
    g_self = g_api.SteamAPI_ISteamUser_GetSteamID(g_user);
    return true;
}

NetIdentity Identity(u64 steamId) {
    NetIdentity id{};
    id.type = 16;
    id.size = 8;
    id.steamId64 = steamId;
    return id;
}

std::string LobbyData(u64 lobby, const char* key) {
    const char* v = g_api.SteamAPI_ISteamMatchmaking_GetLobbyData(g_mm, lobby, key);
    return v ? v : "";
}

void CheckHosting() {
    const bool hosting = net::Hosting();
    if (hosting && !g_hostLobby && !g_pendingCreate) {
        g_pendingCreate = g_api.SteamAPI_ISteamMatchmaking_CreateLobby(g_mm, kLobbyPublic, kLobbyMembers);
        util::Log(L"mod", "steam: server gestart, lobby wordt aangemaakt");
    } else if (!hosting && g_hostLobby) {
        // A map change closes the server for a moment; only a longer absence ends the lobby.
        if (++g_notHostingStreak < 10) return;
        g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_hostLobby);
        g_api.SteamAPI_ISteamFriends_ClearRichPresence(g_friends);
        util::Log(L"mod", "steam: server gestopt, lobby gesloten");
        g_hostLobby = 0;
        g_refreshWanted = true;
    }
    if (hosting) g_notHostingStreak = 0;
}

void PublishLobby() {
    const std::pair<const char*, std::string> data[] = {
        {"game", kGameTag}, {"proto", kProto}, {"title", g_title}, {"ver", SWAT4ONLINE_VERSION},
        {"owner", std::to_string(g_self)},
    };
    for (const auto& kv : data)
        g_api.SteamAPI_ISteamMatchmaking_SetLobbyData(g_mm, g_hostLobby, kv.first, kv.second.c_str());
    const std::string connect = "+connect_lobby " + std::to_string(g_hostLobby);
    g_api.SteamAPI_ISteamFriends_SetRichPresence(g_friends, "connect", connect.c_str());
    g_api.SteamAPI_ISteamFriends_SetRichPresence(g_friends, "status",
                                                 g_title == "tss" ? "SWAT 4: The Stetchkov Syndicate" : "SWAT 4");
}

void RequestList() {
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "game", kGameTag, 0);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "proto", kProto, 0);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "title", g_title.c_str(), 0);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter(g_mm, kDistanceWorldwide);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter(g_mm, 100);
    g_pendingList = g_api.SteamAPI_ISteamMatchmaking_RequestLobbyList(g_mm);
}

void OnLobbyList(unsigned count) {
    std::vector<uint64_t> hosts;
    for (unsigned i = 0; i < count; ++i) {
        const u64 lobby = g_api.SteamAPI_ISteamMatchmaking_GetLobbyByIndex(g_mm, static_cast<int>(i));
        const u64 owner = std::strtoull(LobbyData(lobby, "owner").c_str(), nullptr, 10);
        if (owner && owner != g_self) hosts.push_back(owner);
    }
    if (g_invitedBy) {
        bool present = false;
        for (uint64_t h : hosts) present |= h == g_invitedBy;
        if (!present) hosts.push_back(g_invitedBy);
    }
    static size_t last = static_cast<size_t>(-1);  // log changes only
    if (hosts.size() != last)
        util::Log(L"mod", "steam: " + std::to_string(hosts.size()) + " spellen gevonden, " + std::to_string(count) + " lobby's met de eigen erbij");
    last = hosts.size();
    net::SetSteamHosts(hosts);
}

void JoinHost(u64 owner, const std::string& name) {
    util::Log(L"mod", "steam: uitnodiging aangenomen");
    SetNotice(L"Joining " + util::Widen(name) + L"...");
    engine::Join(net::VirtualAddress(owner) + ":10480");
}

void OnLobbyEntered(u64 lobby) {
    if (lobby == g_hostLobby || lobby != g_invitedTo) return;
    const u64 owner = g_api.SteamAPI_ISteamMatchmaking_GetLobbyOwner(g_mm, lobby);
    // The lobby is only needed to learn who the host is; the game itself connects to that player.
    g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, lobby);
    g_invitedTo = 0;
    if (!owner || owner == g_self) return;
    g_invitedBy = owner;
    const char* name = g_api.SteamAPI_ISteamFriends_GetFriendPersonaName(g_friends, owner);
    JoinHost(owner, name ? name : "Steam");
    g_refreshWanted = true;
}

void JoinInvitation(u64 lobby) {
    if (!lobby) return;
    g_invitedTo = lobby;
    g_api.SteamAPI_ISteamMatchmaking_JoinLobby(g_mm, lobby);
}

void HandleCallResult(u64 call, int callbackId) {
    unsigned char buf[64] = {};
    bool failed = false;
    if (call == g_pendingCreate) {
        g_pendingCreate = 0;
        if (g_api.SteamAPI_ManualDispatch_GetAPICallResult(g_pipe, call, buf, sizeof(buf), kLobbyCreated, &failed) &&
            !failed) {
            int result;
            u64 lobby;
            std::memcpy(&result, buf, 4);
            std::memcpy(&lobby, buf + 8, 8);
            if (result == 1) {
                g_hostLobby = lobby;
                util::Log(L"mod", "steam: lobby aangemaakt");
                PublishLobby();
            } else {
                util::Log(L"mod", "steam: lobby aanmaken mislukt, code " + std::to_string(result));
            }
        }
    } else if (call == g_pendingList) {
        g_pendingList = 0;
        if (g_api.SteamAPI_ManualDispatch_GetAPICallResult(g_pipe, call, buf, sizeof(buf), kLobbyMatchList, &failed) &&
            !failed) {
            unsigned count;
            std::memcpy(&count, buf, 4);
            OnLobbyList(count);
        }
    }
    (void)callbackId;
}

void HandleCallback(const CallbackMsg& m) {
    switch (m.callback) {
        case kApiCallCompleted: {
            u64 call;
            int id;
            std::memcpy(&call, m.param, 8);
            std::memcpy(&id, m.param + 8, 4);
            HandleCallResult(call, id);
            break;
        }
        case kLobbyEnter: {
            u64 lobby;
            std::memcpy(&lobby, m.param, 8);
            OnLobbyEntered(lobby);
            break;
        }
        case kGameLobbyJoinRequested: {
            u64 lobby;
            std::memcpy(&lobby, m.param, 8);
            JoinInvitation(lobby);
            break;
        }
        case kGameRichPresenceJoinRequested: {
            const char* connect = reinterpret_cast<const char*>(m.param + 8);
            const char* p = std::strstr(connect, "+connect_lobby ");
            if (p) JoinInvitation(std::strtoull(p + 15, nullptr, 10));
            break;
        }
        case kNetSessionRequest: {
            NetIdentity id;
            std::memcpy(&id, m.param, sizeof(id));
            g_api.SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(g_nm, &id);
            break;
        }
        case kNetSessionFailed:
            util::Log(L"mod", "steam: verbinding met een speler mislukt");
            break;
        default:
            break;
    }
}

void PumpMessages() {
    void* msgs[64];
    for (;;) {
        int n = g_api.SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(g_nm, kChannel, msgs, 64);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) {
            auto* raw = static_cast<unsigned char*>(msgs[i]);
            const unsigned char* data;
            int size;
            u64 from;
            std::memcpy(&data, raw + 0, 4);
            std::memcpy(&size, raw + 4, 4);
            std::memcpy(&from, raw + 16 + 8, 8);  // m_identityPeer.m_steamID64
            if (size >= 4) {
                uint16_t src = static_cast<uint16_t>((data[0] << 8) | data[1]);
                uint16_t dst = static_cast<uint16_t>((data[2] << 8) | data[3]);
                net::Deliver(from, src, dst, data + 4, static_cast<size_t>(size - 4));
            }
            g_api.SteamAPI_SteamNetworkingMessage_t_Release(msgs[i]);
        }
        if (n < 64) break;
    }
}

// ---- tests without Steam ----------------------------------------------------------------
// SWAT4ONLINE_TESTPEER=<1..4> replaces Steam by UDP between games on this pc, so two of them can
// find and join each other without two Steam accounts.
int g_testId = 0;
SOCKET g_testSocket = INVALID_SOCKET;
constexpr int kTestPort = 47480;

void SendTest(uint64_t peer, const std::vector<uint8_t>& packet) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    to.sin_port = htons(static_cast<u_short>(kTestPort + peer));
    sendto(g_testSocket, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()), 0,
           reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

DWORD WINAPI TestWorker(LPVOID) {
    char buf[8192];
    for (;;) {
        sockaddr_in from{};
        int fl = sizeof(from);
        const int n = recvfrom(g_testSocket, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n < 4) {
            Sleep(1);  // also when another test game has gone away
            continue;
        }
        const auto* d = reinterpret_cast<const uint8_t*>(buf);
        net::Deliver(static_cast<uint64_t>(ntohs(from.sin_port) - kTestPort), static_cast<uint16_t>((d[0] << 8) | d[1]),
                     static_cast<uint16_t>((d[2] << 8) | d[3]), d + 4, static_cast<size_t>(n - 4));
    }
}

DWORD WINAPI TestSetup(LPVOID) {
    // On its own thread: Winsock must not be started while Windows still loads the mod.
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_testSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<u_short>(kTestPort + g_testId));
    const bool ok = bind(g_testSocket, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    std::vector<uint64_t> hosts;
    for (int i = 1; i <= 4; ++i)
        if (i != g_testId) hosts.push_back(static_cast<uint64_t>(i));
    net::SetSteamHosts(hosts);
    util::Log(L"mod", std::string("steam: vervangen door test-speler ") + std::to_string(g_testId) + (ok ? "" : " (MISLUKT)"));
    return TestWorker(nullptr);
}

void StartTestPeers(int id) {
    if (id < 1 || id > 4) return;
    g_testId = id;
    CreateThread(nullptr, 0, TestSetup, nullptr, 0, nullptr);
}

DWORD WINAPI Worker(LPVOID) {
    while (!g_stop) {
        g_api.SteamAPI_ManualDispatch_RunFrame(g_pipe);
        CallbackMsg m;
        while (g_api.SteamAPI_ManualDispatch_GetNextCallback(g_pipe, &m)) {
            HandleCallback(m);
            g_api.SteamAPI_ManualDispatch_FreeLastCallback(g_pipe);
        }
        PumpMessages();

        DWORD now = GetTickCount();
        if (now - g_lastHostCheck > 1000) {
            g_lastHostCheck = now;
            CheckHosting();
        }
        if (!g_pendingList && ((g_refreshWanted && now - g_lastList > 2000) || now - g_lastList > 30000)) {
            g_refreshWanted = false;
            g_lastList = now;
            RequestList();
        }
        Sleep(5);
    }
    if (g_hostLobby) g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_hostLobby);
    return 0;
}

}  // namespace

void Start(const std::wstring& dllDir, const std::string& title) {
    if (g_thread || g_testId) return;
    g_dllDir = dllDir;
    g_title = title;
    wchar_t id[8] = {};
    if (GetEnvironmentVariableW(L"SWAT4ONLINE_TESTPEER", id, 8)) {
        StartTestPeers(_wtoi(id));
        return;
    }
    // Background tests stay off Steam unless asked: a lobby is visible to everyone.
    if (GetEnvironmentVariableW(L"SWAT4ONLINE_TESTMODE", id, 8) && !GetEnvironmentVariableW(L"SWAT4ONLINE_TESTSTEAM", id, 8)) return;
    // Initialise synchronously, before the game creates its Direct3D device, so the
    // Steam overlay (Shift+Tab, invites) can attach to it.
    if (!LoadApi() || !InitSteam()) return;
    g_ready = true;
    util::Log(L"mod", "steam: verbonden (AppID 480)");
    g_thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
}

bool Ready() { return g_ready; }

void SendPacket(uint64_t steamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size) {
    if ((!g_ready && !g_testId) || size > 1200 * 1024) return;
    std::vector<uint8_t> buf(size + 4);
    buf[0] = static_cast<uint8_t>(srcPort >> 8);
    buf[1] = static_cast<uint8_t>(srcPort);
    buf[2] = static_cast<uint8_t>(dstPort >> 8);
    buf[3] = static_cast<uint8_t>(dstPort);
    std::memcpy(buf.data() + 4, data, size);
    if (g_testId) {
        SendTest(steamId, buf);
        return;
    }
    NetIdentity id = Identity(steamId);
    g_api.SteamAPI_ISteamNetworkingMessages_SendMessageToUser(g_nm, &id, buf.data(), static_cast<unsigned>(buf.size()),
                                                              kSendUnreliableNoNagle | kSendAutoRestart, kChannel);
}

void TestInvite(int peer) {
    if (g_testId) JoinHost(static_cast<u64>(peer), "test");
}

void RefreshLobbies() { g_refreshWanted = true; }

std::wstring Notice() {
    std::lock_guard<std::mutex> lock(g_noticeLock);
    if (g_notice.empty() || GetTickCount() - g_noticeAt > 8000) return {};
    return g_notice;
}

}  // namespace steam
