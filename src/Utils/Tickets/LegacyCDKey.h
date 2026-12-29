#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace LegacyCDKey {

// Deterministic Crockford base32 key (XXXX-XXXX-XXXX-XXXX, 19 chars) from appId+accountId.
std::string Synthesize(uint32_t appId, uint32_t accountId);

// Lua override first, else synthesized; nullopt if the app is not managed.
std::optional<std::string> Resolve(uint32_t appId, uint32_t accountId);

} // namespace LegacyCDKey
