#include "NetPacketLogic.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "Utils/Metadata/ProtoFields.h"

namespace NetPacketLogic {

bool ParseManifestRequest(const uint8_t* pBody, uint32_t cbBody, uint32_t& appId, uint32_t& depotId,
                          uint64_t& manifestId) {
    appId = 0;
    depotId = 0;
    manifestId = 0;

    ProtoFields::Walker walker(pBody, cbBody);
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        if (f.wire != ProtoFields::WireVarint)
            continue;
        if (f.field == 1)
            appId = static_cast<uint32_t>(f.payloadSize);
        else if (f.field == 2)
            depotId = static_cast<uint32_t>(f.payloadSize);
        else if (f.field == 3)
            manifestId = f.payloadSize;
    }
    return depotId != 0 && manifestId != 0;
}

void ParseProtoHeader(const uint8_t* pHdr, uint32_t cbHdr, uint64_t& jobidSource, uint64_t& jobidTarget,
                      std::string& targetJobName) {
    jobidSource = 0;
    jobidTarget = 0;
    targetJobName.clear();

    // Best-effort like the historical loop: a truncated tail keeps whatever
    // fields were already decoded (jobids default to 0, routing then misses).
    ProtoFields::Walker walker(pHdr, cbHdr);
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        if (f.field == 10 && (f.wire == ProtoFields::WireVarint || f.wire == ProtoFields::WireFixed64)) {
            if (f.wire == ProtoFields::WireVarint)
                jobidSource = f.payloadSize;
            else
                std::memcpy(&jobidSource, f.payload, 8);
        } else if (f.field == 11 && (f.wire == ProtoFields::WireVarint || f.wire == ProtoFields::WireFixed64)) {
            if (f.wire == ProtoFields::WireVarint)
                jobidTarget = f.payloadSize;
            else
                std::memcpy(&jobidTarget, f.payload, 8);
        } else if (f.field == 12 && f.wire == ProtoFields::WireLengthDelim) {
            targetJobName.assign(reinterpret_cast<const char*>(f.payload), static_cast<size_t>(f.payloadSize));
        }
    }
}

void ExtractStringKVs(const uint8_t* data, uint32_t size, std::vector<std::pair<std::string, std::string>>& out) {
    uint32_t pos = 0;
    int depth = 0;
    auto readCStr = [&](std::string& s) -> bool {
        uint32_t start = pos;
        while (pos < size && data[pos] != 0)
            ++pos;
        if (pos >= size)
            return false;
        s.assign(reinterpret_cast<const char*>(data + start), pos - start);
        ++pos;
        return true;
    };
    while (pos < size) {
        uint8_t type = data[pos++];
        if (type == 0x08) {
            if (depth > 0) {
                --depth;
                continue;
            }
            break;
        }
        if (type == 0x00) {
            std::string name;
            if (!readCStr(name))
                return;
            ++depth;
        } else if (type == 0x01) {
            std::string key;
            std::string value;
            if (!readCStr(key) || !readCStr(value))
                return;
            out.emplace_back(std::move(key), std::move(value));
        } else {
            return;
        }
    }
}

uint32_t ParseGamesPlayedTopmost(const uint8_t* pBody, uint32_t cbBody) {
    uint32_t topmost = 0;
    ProtoFields::Walker walker(pBody, cbBody);
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        if (f.field == 1 && f.wire == ProtoFields::WireLengthDelim) {
            // GamePlayed.game_id = 2 (fixed64); field 1 is steam_id_gs.
            auto gameId = ProtoFields::GetScalarField(f.payload, static_cast<uint32_t>(f.payloadSize), 2);
            if (gameId)
                topmost = static_cast<uint32_t>(*gameId & 0xFFFFFFFFull);
        }
    }
    return topmost;
}

std::vector<std::pair<std::string, std::string>> ParseRPUploadKVs(const uint8_t* pBody, uint32_t cbBody) {
    std::vector<std::pair<std::string, std::string>> out;
    // CMsgClientRichPresenceUpload.rich_presence_kv = 1 (bytes)
    ProtoFields::Walker walker(pBody, cbBody);
    ProtoFields::FieldSpan f;
    while (walker.Next(f)) {
        if (f.field == 1 && f.wire == ProtoFields::WireLengthDelim) {
            ExtractStringKVs(f.payload, static_cast<uint32_t>(f.payloadSize), out);
        }
    }
    return out;
}

} // namespace NetPacketLogic