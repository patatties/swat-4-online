// Winsock hooks: game traffic to virtual addresses (127.77.x.y) goes over Steam Networking
// (relayed by Valve, no port forwarding). LAN broadcasts are sent to every Steam host too, so
// Steam games answer the game's own LAN browser and show up in Join Game like any other server.
// Everything else is untouched.
//
// Steam message format: u16 srcPort, u16 dstPort (network order), then the UDP payload.
#include "net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <unordered_map>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "steam.h"

namespace net {
namespace {

constexpr uint32_t kVirtualNet = (127u << 24) | (77u << 16);  // 127.77.0.0/16
constexpr uint32_t kVirtualMask = 0xFFFF0000u;
// SWAT 4 binds the join port here; the query and stats ports follow right after it.
constexpr uint16_t kFirstGamePort = 10480;

decltype(&::sendto) oSendto;
decltype(&::recvfrom) oRecvfrom;
decltype(&::recvfrom) oRecvfrom1;  // wsock32 version, when it is not a forwarder
decltype(&::select) oSelect;
decltype(&::bind) oBind;
decltype(&::closesocket) oClosesocket;

bool g_loopbackOnly = false;

struct Packet {
    uint32_t fromIp;  // host order
    uint16_t fromPort;
    std::vector<uint8_t> data;
};
struct Socket {
    uint16_t port = 0;
    bool server = false;  // bound to an explicit game port
    std::deque<Packet> queue;
};
std::mutex g_sockLock;
std::unordered_map<SOCKET, Socket> g_socks;  // bound UDP sockets

std::mutex g_mapLock;
std::unordered_map<uint64_t, uint32_t> g_ipBySteam;
std::unordered_map<uint32_t, uint64_t> g_steamByIp;
uint32_t g_nextHostPart = 2;
std::vector<uint64_t> g_hosts;

bool IsVirtual(uint32_t ipHost) { return (ipHost & kVirtualMask) == kVirtualNet; }

// Registers a UDP socket under its local port. Returns that port, 0 when it has none.
uint16_t Track(SOCKET s, bool explicitPort) {
    {
        std::lock_guard<std::mutex> lock(g_sockLock);
        auto it = g_socks.find(s);
        if (it != g_socks.end()) return it->second.port;
    }
    int type = 0, tl = sizeof(type);
    if (getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &tl) != 0 || type != SOCK_DGRAM) return 0;
    sockaddr_in local{};
    int ll = sizeof(local);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &ll) != 0 || local.sin_family != AF_INET) return 0;
    const uint16_t port = ntohs(local.sin_port);
    if (!port) return 0;
    std::lock_guard<std::mutex> lock(g_sockLock);
    Socket& k = g_socks[s];
    k.port = port;
    k.server = explicitPort && port >= kFirstGamePort;
    if (explicitPort) util::Log(L"mod", "net: poort " + std::to_string(port) + " open");
    return port;
}

int WSAAPI hkBind(SOCKET s, const sockaddr* addr, int len) {
    sockaddr_in a{};
    if (addr && addr->sa_family == AF_INET && len >= static_cast<int>(sizeof(a))) {
        a = *reinterpret_cast<const sockaddr_in*>(addr);
        // Tests: never listen on the network, so the Windows firewall has nothing to ask.
        if (g_loopbackOnly) a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int r = oBind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
        if (r == 0) Track(s, a.sin_port != 0);
        return r;
    }
    return oBind(s, addr, len);
}

// A socket that sends before it is bound gets its port from Windows on the first send.
uint16_t PortOf(SOCKET s) {
    uint16_t port = Track(s, false);
    if (port) return port;
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = g_loopbackOnly ? htonl(INADDR_LOOPBACK) : 0;
    if (oBind(s, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0) return 0;
    return Track(s, false);
}

int WSAAPI hkSendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
    if (!to || tolen < static_cast<int>(sizeof(sockaddr_in)) || to->sa_family != AF_INET || len < 0)
        return oSendto(s, buf, len, flags, to, tolen);
    const auto* in = reinterpret_cast<const sockaddr_in*>(to);
    const uint32_t ip = ntohl(in->sin_addr.s_addr);
    const uint16_t port = ntohs(in->sin_port);
    if (IsVirtual(ip)) {
        uint64_t sid = 0;
        {
            std::lock_guard<std::mutex> lock(g_mapLock);
            auto it = g_steamByIp.find(ip);
            if (it != g_steamByIp.end()) sid = it->second;
        }
        const uint16_t from = sid ? PortOf(s) : 0;
        if (!from) {
            WSASetLastError(WSAEHOSTUNREACH);
            return SOCKET_ERROR;
        }
        steam::SendPacket(sid, from, port, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(len));
        return len;
    }
    // Only the global broadcast is a LAN search; the port is the game's query port.
    if (ip == 0xFFFFFFFFu) {
        std::vector<uint64_t> hosts;
        {
            std::lock_guard<std::mutex> lock(g_mapLock);
            hosts = g_hosts;
        }
        const uint16_t from = PortOf(s);
        if (from)
            for (uint64_t h : hosts)
                steam::SendPacket(h, from, port, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(len));
        steam::RefreshLobbies();
        const int r = oSendto(s, buf, len, flags, to, tolen);
        return r == SOCKET_ERROR && from ? len : r;  // no LAN is no reason to skip the Steam games
    }
    return oSendto(s, buf, len, flags, to, tolen);
}

bool Pop(SOCKET s, Packet* out) {
    std::lock_guard<std::mutex> lock(g_sockLock);
    auto it = g_socks.find(s);
    if (it == g_socks.end() || it->second.queue.empty()) return false;
    *out = std::move(it->second.queue.front());
    it->second.queue.pop_front();
    return true;
}

bool Pending(SOCKET s) {
    std::lock_guard<std::mutex> lock(g_sockLock);
    auto it = g_socks.find(s);
    return it != g_socks.end() && !it->second.queue.empty();
}

int Receive(decltype(&::recvfrom) original, SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    Packet p;
    if ((flags & MSG_PEEK) || !Pop(s, &p)) return original(s, buf, len, flags, from, fromlen);
    int n = static_cast<int>(p.data.size());
    if (n > len) n = len;
    if (n) std::memcpy(buf, p.data.data(), static_cast<size_t>(n));
    if (from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in))) {
        sockaddr_in in{};
        in.sin_family = AF_INET;
        in.sin_addr.s_addr = htonl(p.fromIp);
        in.sin_port = htons(p.fromPort);
        std::memcpy(from, &in, sizeof(in));
        *fromlen = sizeof(in);
    }
    return n;
}
int WSAAPI hkRecvfrom(SOCKET s, char* b, int l, int f, sockaddr* a, int* al) { return Receive(oRecvfrom, s, b, l, f, a, al); }
int WSAAPI hkRecvfrom1(SOCKET s, char* b, int l, int f, sockaddr* a, int* al) { return Receive(oRecvfrom1, s, b, l, f, a, al); }

int WSAAPI hkSelect(int nfds, fd_set* rd, fd_set* wr, fd_set* ex, const timeval* timeout) {
    if (rd) {
        fd_set ready;
        FD_ZERO(&ready);
        for (u_int i = 0; i < rd->fd_count; ++i)
            if (Pending(rd->fd_array[i])) FD_SET(rd->fd_array[i], &ready);
        if (ready.fd_count) {
            // Report what is there now; the game asks again for the rest.
            *rd = ready;
            if (wr) FD_ZERO(wr);
            if (ex) FD_ZERO(ex);
            return static_cast<int>(ready.fd_count);
        }
    }
    return oSelect(nfds, rd, wr, ex, timeout);
}

int WSAAPI hkClosesocket(SOCKET s) {
    {
        std::lock_guard<std::mutex> lock(g_sockLock);
        g_socks.erase(s);
    }
    return oClosesocket(s);
}

}  // namespace

bool Install(bool loopbackOnly) {
    g_loopbackOnly = loopbackOnly;
    HMODULE ws2 = LoadLibraryW(L"ws2_32.dll"), ws1 = LoadLibraryW(L"wsock32.dll");
    auto hook = [&](HMODULE dll, const char* name, void* detour, void** original) {
        FARPROC target = dll ? GetProcAddress(dll, name) : nullptr;
        const bool ok = target && MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, original) == MH_OK;
        if (!ok) util::Log(L"mod", std::string("net: hook mislukt: ") + name);
        return ok;
    };
    bool ok = hook(ws2, "sendto", reinterpret_cast<void*>(&hkSendto), reinterpret_cast<void**>(&oSendto));
    ok &= hook(ws2, "recvfrom", reinterpret_cast<void*>(&hkRecvfrom), reinterpret_cast<void**>(&oRecvfrom));
    ok &= hook(ws2, "select", reinterpret_cast<void*>(&hkSelect), reinterpret_cast<void**>(&oSelect));
    ok &= hook(ws2, "bind", reinterpret_cast<void*>(&hkBind), reinterpret_cast<void**>(&oBind));
    ok &= hook(ws2, "closesocket", reinterpret_cast<void*>(&hkClosesocket), reinterpret_cast<void**>(&oClosesocket));
    // The game imports WSOCK32. Its functions forward to WS2_32, except recvfrom.
    for (const char* n : {"sendto", "recvfrom", "select", "bind", "closesocket"}) {
        FARPROC a = ws1 ? GetProcAddress(ws1, n) : nullptr;
        if (!a || a == GetProcAddress(ws2, n)) continue;
        if (std::strcmp(n, "recvfrom") == 0)
            ok &= hook(ws1, n, reinterpret_cast<void*>(&hkRecvfrom1), reinterpret_cast<void**>(&oRecvfrom1));
        else
            util::Log(L"mod", std::string("net: wsock32!") + n + " wordt niet doorgestuurd en is niet gehookt");
    }
    return ok;
}

bool Hosting() {
    std::lock_guard<std::mutex> lock(g_sockLock);
    for (const auto& kv : g_socks)
        if (kv.second.server) return true;
    return false;
}

uint32_t VirtualIpFor(uint64_t steamId) {
    std::lock_guard<std::mutex> lock(g_mapLock);
    auto it = g_ipBySteam.find(steamId);
    if (it != g_ipBySteam.end()) return it->second;
    uint32_t ip;
    do ip = kVirtualNet | (g_nextHostPart++ & 0xFFFF);
    while ((ip & 0xFF) == 0xFF || (ip & 0xFF) == 0);
    g_ipBySteam[steamId] = ip;
    g_steamByIp[ip] = steamId;
    return ip;
}

std::string VirtualAddress(uint64_t steamId) {
    const uint32_t ip = VirtualIpFor(steamId);
    return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." + std::to_string((ip >> 8) & 0xFF) +
           "." + std::to_string(ip & 0xFF);
}

void Deliver(uint64_t fromSteamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size) {
    const uint32_t ip = VirtualIpFor(fromSteamId);
    std::lock_guard<std::mutex> lock(g_sockLock);
    for (auto& kv : g_socks) {
        if (kv.second.port != dstPort) continue;
        if (kv.second.queue.size() < 2048) kv.second.queue.push_back({ip, srcPort, std::vector<uint8_t>(data, data + size)});
        return;
    }
}

void SetSteamHosts(const std::vector<uint64_t>& hosts) {
    for (uint64_t h : hosts) VirtualIpFor(h);
    std::lock_guard<std::mutex> lock(g_mapLock);
    g_hosts = hosts;
}

}  // namespace net
