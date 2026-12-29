#pragma once
#include <cstdint>

// Donor SteamID for achievement/stats spoofing. Priority: Lua setStatSteamid >
// persistent cache > stats.opensteamtool.com/<appid> (plain uint64 body).
// Governed by the [stats] enable_api switch.
namespace StatsClient {

// Cache-only (Lua override, then disk); never networks, safe on the packet-send thread.
uint64_t TryGetDonorSteamId(uint32_t appId);

// Blocking: cache then network. Off the hot path only; hooks prefer PrefetchDonorSteamId.
bool GetDonorSteamId(uint32_t appId, uint64_t* outSteamId);

// Warms the cache on a detached thread; deduplicated per app while in flight.
void PrefetchDonorSteamId(uint32_t appId);

uint64_t GetCachedSteamId(uint32_t appId);
void StoreSteamId(uint32_t appId, uint64_t steamId);

} // namespace StatsClient
