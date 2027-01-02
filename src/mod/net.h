#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace net {

// Hooks Winsock so that addresses in 127.77.0.0/16 are carried over Steam: Steam players
// behave like players on the same LAN. loopbackOnly (tests) keeps all other sockets on 127.0.0.1.
bool Install(bool loopbackOnly);

// True while this game runs a multiplayer server; false as soon as it stops.
bool Hosting();

void LanHost(bool tss, const std::string& map, const std::string& mode);
void LeaveLan();

// Virtual IPv4 address (host byte order) for a Steam user, assigned on first use.
uint32_t VirtualIpFor(uint64_t steamId);
std::string VirtualAddress(uint64_t steamId);

// A packet that arrived over Steam: queue it for the game's socket on dstPort.
void Deliver(uint64_t fromSteamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size);

// Steam users that LAN broadcasts are also sent to (owners of the lobbies).
void SetSteamHosts(const std::vector<uint64_t>& hosts);

}  // namespace net
