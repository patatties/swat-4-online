#pragma once

#include <shellapi.h>
#include <algorithm>
#include <initializer_list>
#include <string>
#include <vector>

#include "../common/util.h"
#include "../common/lan.h"
#include "vfs.h"

namespace host {
inline bool Expansion() {
    const auto exe = util::ModulePath(nullptr);
    return _wcsicmp(exe.substr(exe.find_last_of(L'\\') + 1).c_str(), L"Swat4X.exe") == 0;
}

// No raw URL or console text. Match SwatServerSetupMenu.LoadSelectedMap and
// ServerSettings (config SwatGUIState); keep the player's own rotation intact.
inline bool Prepare(const std::wstring& base, const std::wstring& home, std::wstring& map, std::string& join, std::string& gameType) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    std::vector<std::wstring> a(argv, argv + argc);
    LocalFree(argv);
    if (std::find(a.begin(), a.end(), L"--join-lan") != a.end()) {
        if (argc != 3 || a[1] != L"--join-lan" || !lan::Endpoint(a[2])) return false;
        join = util::Narrow(a[2]);
        return true;
    }
    if (argc < 2 || a[1] != L"--host-lan") return true;
    if (argc < 8) return false;
    const bool coop = a[2] == L"coop";
    const char* mode = coop ? "COOP" : a[2] == L"barricade" ? "BarricadedSuspects" :
                       a[2] == L"vip" ? "VIPEscort" : a[2] == L"rapid" ? "RapidDeployment" : nullptr;
    auto listed = [&](int i, std::initializer_list<const wchar_t*> choices) {
        return std::find(choices.begin(), choices.end(), a[i]) != choices.end();
    };
    if (!mode || argc != (coop ? 8 : 9) ||
        !listed(3, {L"FoodWall", L"FairfaxResidence", L"ConvenienceStore", L"ABomb", L"AutoGarage", L"RedLibrary",
                    L"Casino", L"JewelryHeist", L"Tenement", L"Hospital", L"ArmsDeal", L"Hotel", L"DNA"}) ||
        !listed(4, {L"0", L"0.5", L"1"}) || !listed(5, {L"0", L"300", L"600", L"900", L"1800"}) ||
        !listed(6, {L"1", L"3", L"5", L"10"}) || !listed(7, {L"0", L"1"}) ||
        (!coop && !listed(8, {L"0", L"1"}))) return false;
    gameType = util::Narrow(a[2]);
    map = (coop ? L"SP-" : L"MP-") + a[3];
    const bool tss = Expansion();
    const std::wstring dir = tss ? L"ContentExpansion\\System\\" : L"Content\\System\\";
    auto ini = util::ReadTextFile(base + L"\\" + dir + L"DefSwatGUIState.ini");
    const size_t start = ini.find("[SwatGame.ServerSettings]");
    if (start == std::string::npos) return false;
    std::string settings = std::string("[SwatGame.ServerSettings]\r\nGameType=MPM_") + mode +
        "\r\nServerName=SWAT 4 LAN\r\nbPassworded=False\r\nPassword=\r\nbLAN=True\r\nMapIndex=0\r\nNumMaps=1\r\nMaps[0]=" +
        util::Narrow(map) + "\r\nMaxPlayers=" + (coop ? "5" : "16") + "\r\nFriendlyFireAmount=" + util::Narrow(a[4]) +
        "\r\nRoundTimeLimit=" + util::Narrow(a[5]) + "\r\nNumRounds=" + util::Narrow(a[6]) +
        "\r\nbShowTeammateNames=" + (a[7] == L"1" ? "True" : "False") +
        "\r\nbNoRespawn=" + (coop || a[8] == L"0" ? "True" : "False") +
        "\r\nDeathLimit=50\r\nPostGameTimeLimit=15\r\nMPMissionReadyTime=90\r\nbShowEnemyNames=False\r\n"
        "bQuickRoundReset=True\r\nDesiredMPEntryPoint=ET_Primary\r\n\r\n";
    const size_t next = ini.find("\n[", start);
    ini.replace(start, next == std::string::npos ? next : next + 1 - start, settings);
    auto file = home + L"\\" + dir + L"TwoFlyLAN.ini";
    if (!util::WriteTextFile(file, ini)) return false;
    vfs::HostSettings(dir + L"SwatGUIState.ini", file);
    return true;
}
}  // namespace host