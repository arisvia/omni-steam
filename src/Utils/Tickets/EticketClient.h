#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace EticketClient {

struct FreshTicketResult {
    std::vector<uint8_t> eticket;
    std::vector<uint8_t> appticket;
    uint64_t steamId = 0;
};

// Returns configured backend URL (from Lua seteticketurl or compile-time default)
std::string GetEticketUrl();

// Fresh Denuvo ticket bound to the launch nonce; nullopt -> caller falls back to static tickets.
std::optional<FreshTicketResult> FetchFreshEticket(uint32_t appId, std::span<const uint8_t> nonce,
                                                   uint64_t existingSteamId = 0);

void ClearCache();

} // namespace EticketClient
