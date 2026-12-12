#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace steam {

// Loads steam_api.dll (Spacewar, AppID 480) and starts the Steam worker thread.
// Without a running Steam client everything here is a no-op and the game plays as usual.
// title keeps SWAT 4 ("swat4") and The Stetchkov Syndicate ("tss") lobbies apart.
void Start(const std::wstring& dllDir, const std::string& title);
bool Ready();

// Sends one game packet to a Steam user over Steam Networking (relayed, unreliable).
void SendPacket(uint64_t steamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size);

// Ask for a fresh lobby list soon (called when the game searches the LAN).
void RefreshLobbies();

// A short line for the overlay, such as an accepted invitation (empty when there is none).
std::wstring Notice();

// Tests without Steam: act as if an invitation of that test player was accepted.
void TestInvite(int peer);

}  // namespace steam
