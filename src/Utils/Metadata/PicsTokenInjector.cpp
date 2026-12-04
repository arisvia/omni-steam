#include "PicsTokenInjector.h"

#include <cstdint>
#include <string>
#include <vector>

#include "Utils/Config/LuaConfig.h"
#include "Utils/Metadata/ProtoFields.h"

namespace PicsTokenInjector {

namespace {

using ProtoFields::WriteVarint;
constexpr uint8_t kAccessTokenTag = 0x10; // field 2, wire type 0
constexpr uint32_t kMaxTokenString = 32;

uint64_t ResolveConfiguredToken(uint32_t appId) {
    // A configured access token is itself the intent signal: patching is
    // keyed on token presence, so no additional unlock/depot registration
    // requirement (the old HasApp/HasDepot gate broke exactly the
    // token-only configuration the PICS injector exists to serve).
    std::string token = LuaConfig::GetAccessToken(appId);
    if (token.empty() || token.size() > kMaxTokenString)
        return 0;
    try {
        size_t consumed = 0;
        uint64_t value = std::stoull(token, &consumed);
        if (consumed != token.size())
            return 0;
        return value;
    } catch (...) {
        return 0;
    }
}

// Appends the configured access_token to one App entry when needed.
// Returns false when the entry is malformed or already carries the right token.
bool PatchAppEntry(const uint8_t* data, uint64_t len, std::vector<uint8_t>& out) {
    uint32_t appId = 0;
    bool hasAppId = false;
    uint64_t currentToken = 0;
    bool hasCurrentToken = false;

    ProtoFields::Walker walker(data, static_cast<uint32_t>(len));
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        if (f.wire != ProtoFields::WireVarint)
            continue;
        if (f.field == 1) {
            appId = static_cast<uint32_t>(f.payloadSize);
            hasAppId = true;
        } else if (f.field == 2) {
            currentToken = f.payloadSize;
            hasCurrentToken = true;
        }
    }
    if (walker.Malformed())
        return false; // malformed entry: truncated varints must never be patched
                      // (TestTruncatedVarintRejected pins this contract)

    if (!hasAppId || appId == 0)
        return false;

    uint64_t desiredToken = ResolveConfiguredToken(appId);
    if (desiredToken == 0)
        return false;
    if (hasCurrentToken && currentToken == desiredToken)
        return false;

    out.assign(data, data + len);
    out.push_back(kAccessTokenTag);
    WriteVarint(out, desiredToken);
    return true;
}

} // namespace

bool PatchProductInfoRequest(const uint8_t* body, uint32_t cbBody, std::vector<uint8_t>& out) {
    constexpr uint32_t kMaxInputBytes = 1u << 20;
    if (!body || cbBody == 0 || cbBody > kMaxInputBytes)
        return false;

    std::vector<uint8_t> patched;
    patched.reserve(cbBody + 32);
    bool modified = false;

    ProtoFields::Walker walker(body, cbBody);
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        std::vector<uint8_t> patchedEntry;
        if (f.field == 1 && f.wire == ProtoFields::WireLengthDelim &&
            PatchAppEntry(f.payload, f.payloadSize, patchedEntry)) {
            // Re-emit with a fresh length prefix around the patched entry.
            ProtoFields::AppendBytesField(patched, 1, patchedEntry);
            modified = true;
        } else {
            patched.insert(patched.end(), f.fieldStart, f.end);
        }
    }
    if (walker.Malformed())
        return false; // malformed request: leave the original untouched

    if (!modified)
        return false;

    out.swap(patched);
    return true;
}

} // namespace PicsTokenInjector
