#include <cstdio>
#include <vector>
#include <string>
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d\n", __LINE__); return 1; } } while (0)
#include "../src/common/lan.h"
#include "../src/mod/net.cpp"
#include "../src/mod/engine.cpp"
namespace util {
std::string log;
void Log(const wchar_t*, const std::string& s) { log = s; }
std::wstring Widen(const std::string& s, UINT) { return {s.begin(), s.end()}; }
std::string Narrow(const std::wstring& s, UINT) { return {s.begin(), s.end()}; }
}
std::vector<std::wstring> executed;
int __fastcall capture(void*, void*, const wchar_t* command, void*) {
    executed.emplace_back(command);
    return 1;
}
namespace steam {
void RefreshLobbies() {}
void SendPacket(uint64_t, uint16_t, uint16_t, const uint8_t*, size_t) { std::abort(); }
}
MH_STATUS WINAPI MH_CreateHook(LPVOID, LPVOID, LPVOID*) { return MH_ERROR_NOT_INITIALIZED; }

namespace {
sockaddr_in local(unsigned short port, unsigned ip = INADDR_LOOPBACK) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    return a;
}
SOCKET bound(unsigned short port, unsigned ip = INADDR_LOOPBACK) {
    auto s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    auto a = local(port, ip);
    DWORD ms = 100;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&ms, sizeof ms) ||
        net::hkBind(s, (sockaddr*)&a, sizeof a)) return INVALID_SOCKET;
    return s;
}
int send(SOCKET s, sockaddr_in to, const std::string& data) {
    return net::hkSendto(s, data.data(), int(data.size()), 0, (sockaddr*)&to, sizeof to);
}
std::string receive(SOCKET s, sockaddr_in& from) {
    char b[512]; int len = sizeof from;
    int n = net::hkRecvfrom(s, b, sizeof b, 0, (sockaddr*)&from, &len);
    return n > 0 ? std::string(b, n) : "";
}
int missingStatus = 0;
int exercise(bool tss, const std::string& mode, const std::string& native) {
    auto client = bound(0), guest = bound(0, 0x7f5a0002), game = bound(10480), browser = bound(10481);
    CHECK(client != INVALID_SOCKET && game != INVALID_SOCKET && guest != INVALID_SOCKET && browser != INVALID_SOCKET);
    sockaddr_in src{};
    auto target = local(10480);
    const std::string ask = "\xff\xff\xff\xffgetinfo party";
    CHECK(send(guest, target, "game") == 4 && receive(game, src) == "game");
    CHECK(ntohl(src.sin_addr.s_addr) == 0x7f5a0002 && send(game, src, "reply") == 5 && receive(guest, src) == "reply");
    CHECK(send(client, target, ask) > 0 && receive(game, src) == ask); // ordinary PLAY
    net::hkClosesocket(game);
    net::hkClosesocket(browser);
    net::LanHost(tss, "FoodWall", mode);
    game = bound(10480);
    browser = bound(10481);
    CHECK(game != INVALID_SOCKET && browser != INVALID_SOCKET);
    CHECK(send(client, target, ask + "!") > 0 && receive(game, src) == ask + "!");
    CHECK(send(client, local(10481), ask) > 0 && receive(browser, src) == ask);
    const std::string slots = mode == "coop" ? "5" : "16";
    struct Case { std::string count; bool visible; bool password = false, truncated = false, stopped = false; };
    for (const Case& c : {Case{"1", true}, Case{slots, true}, Case{"2", true},
                          Case{mode == "coop" ? "6" : "17", false}, Case{"0", false}, Case{"x", false},
                          Case{slots, false, true}, Case{slots, false, false, true}, Case{slots, false, false, false, true}}) {
        CHECK(send(client, target, ask) > 0 && receive(game, src).empty());
        auto query = receive(browser, src);
        CHECK(query.size() == 15 && query.substr(0, 3) == std::string("\xfe\xfd\0", 3));
        CHECK(query.substr(7) == std::string("\5\4\10\12\23\6\0\0", 8));
        CHECK(ntohs(src.sin_port) == 10480);
        std::string result = std::string(1, '\0') + query.substr(3, 4) + "10480" + '\0' +
            c.count + '\0' + slots + '\0' + (c.password ? "1" : "0") + '\0' + native + '\0';
        if (c.truncated) result.pop_back();
        if (c.stopped) {
            if (tss) net::LeaveLan();
            else net::hkClosesocket(game);
        }
        CHECK(send(browser, src, result) == int(result.size()));
        auto answer = receive(client, src);
        if (!c.visible) { CHECK(answer.empty()); continue; }
        if (answer.empty()) {
            std::printf("FAIL %s %s missing %s/%s status\n", tss ? "TSS" : "Original", mode.c_str(), c.count.c_str(), slots.c_str());
            ++missingStatus;
            continue;
        }
        CHECK(ntohs(src.sin_port) == 10480 && src.sin_addr.s_addr == target.sin_addr.s_addr);
        CHECK(answer == "\xff\xff\xff\xffinfoResponse\n\\challenge\\party\\clients\\" + c.count + "\\sv_maxclients\\" + slots +
              "\\isPrivate\\0\\gamename\\" + (tss ? "tss" : "swat4") + "\\protocol\\1\\mapname\\FoodWall\\gametype\\" + mode + "\\listening\\1");
    }
    if (tss) net::hkClosesocket(game);
    for (auto s : {browser, client, guest}) net::hkClosesocket(s);
    std::printf("%s %s UDP checked\n", tss ? "TSS" : "Original", mode.c_str());
    return 0;
}
}  // namespace
int main() {
    void* output = nullptr;
    engine::g_log = &output;
    engine::oExec = capture;
    for (auto edition : {L"--original", L"--tss"}) {
        executed.clear();
        output = engine::g_exec = nullptr;
        engine::Join("127.0.0.1:1024");
        engine::Pump();
        engine::g_exec = &output;
        engine::Pump();
        CHECK(executed.empty());
        output = &output;
        engine::Pump();
        engine::Pump();
        CHECK(executed.size() == 1 && executed[0] == L"open 127.0.0.1:1024");
        CHECK(util::log.find("127.") == std::string::npos);
        CHECK(lan::Launcher({edition, L"--join-lan", L"127.0.0.1:1024"}));
        CHECK(lan::Launcher({edition, L"--join-lan", L"127.0.0.1:65535"}));
        CHECK(lan::Launcher({edition, L"--host-lan", L"coop"}));
        for (auto bad : {L"127.77.0.2:10480", L"127.90.0.2:10480", L"localhost:4000", L"127.0.0.1:65536",
                         L"127.0.0.1:1023", L"127.0.0.1:01234", L"127.0.0.1:5000?x", L"127.0.0.1:4000 "})
            CHECK(!lan::Launcher({edition, L"--join-lan", bad}));
        CHECK(!lan::Launcher({edition, L"--join-lan"}));
        CHECK(!lan::Launcher({edition, L"--join-lan", L"127.0.0.1:1234", L"--host-lan"}));
    }
    CHECK(!lan::Launcher({L"--join-lan", L"127.0.0.1:1234"}));
    std::puts("Original + TSS: launch checks passed");
    WSADATA wsa{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    net::oBind = bind; net::oSendto = sendto; net::oRecvfrom = recvfrom; net::oClosesocket = closesocket;
    for (bool tss : {false, true}) {
        CHECK(!exercise(tss, "coop", "CO-OP"));
        CHECK(!exercise(tss, "barricade", "Barricaded Suspects"));
        CHECK(!exercise(tss, "rapid", "Rapid Deployment"));
        CHECK(!exercise(tss, "vip", "VIP Escort"));
    }
    WSACleanup();
    CHECK(missingStatus == 0);
}