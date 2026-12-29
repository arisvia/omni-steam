#pragma once
#include <cstdint>
#include <vector>

// Injects configured access tokens into CMsgClientPICSProductInfoRequest (eMsg 8903).
// Protobuf layout (SteamKit):
//   CMsgClientPICSProductInfoRequest { repeated App apps = 1; }
//   App { optional uint32 appid = 1; optional uint64 access_token = 2; }
// Appended access_token varint wins (last scalar occurrence overrides).
namespace PicsTokenInjector {

// Rewrites App entries with a configured non-zero token, other fields byte-for-byte.
// False on malformed body or no modification needed (out left untouched).
bool PatchProductInfoRequest(const uint8_t* body, uint32_t cbBody, std::vector<uint8_t>& out);

} // namespace PicsTokenInjector
