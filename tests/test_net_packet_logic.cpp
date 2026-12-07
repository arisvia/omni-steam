// CM packet business-logic regression (NetPacketLogic): the parsers the
// send/recv hooks route on, exercised without hooks or Steam. Covers the
// GetManifestRequestCode request shape, proto-header jobid/name decoding
// (varint AND fixed64), the binary KV1 RichPresence walker and games_played
// topmost selection, including malformed/truncated inputs.
#include "omni_check.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "Utils/Metadata/ProtoFields.h"

#include "Hook/NetPacketLogic.h"

namespace {

std::vector<uint8_t> Bytes(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

void TestParseManifestRequest() {
    std::vector<uint8_t> body;
    ProtoFields::AppendVarintField(body, 1, 570);         // app_id
    ProtoFields::AppendVarintField(body, 2, 571);         // depot_id
    ProtoFields::AppendVarintField(body, 3, 0x123456789); // manifest_gid (>32 bits)
    uint32_t app = 0, depot = 0;
    uint64_t gid = 0;
    OMNI_CHECK(NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));
    OMNI_CHECK(app == 570 && depot == 571 && gid == 0x123456789ull);

    // Unknown fields are skipped, later occurrences win (protobuf semantics).
    body.clear();
    ProtoFields::AppendBytesField(body, 99, Bytes("noise"));
    ProtoFields::AppendVarintField(body, 2, 111);
    ProtoFields::AppendVarintField(body, 3, 222);
    ProtoFields::AppendVarintField(body, 2, 333); // override
    OMNI_CHECK(NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));
    OMNI_CHECK(app == 0 && depot == 333 && gid == 222); // missing app_id tolerated

    // Both depot and gid must be non-zero for the request to route.
    body.clear();
    ProtoFields::AppendVarintField(body, 1, 570);
    OMNI_CHECK(!NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));
    body.clear();
    ProtoFields::AppendVarintField(body, 2, 571);
    OMNI_CHECK(!NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));
    OMNI_CHECK(!NetPacketLogic::ParseManifestRequest(nullptr, 0, app, depot, gid));

    // Wrong wire type does not count as the field.
    body.clear();
    ProtoFields::AppendFixed64Field(body, 2, 571);
    ProtoFields::AppendVarintField(body, 3, 222);
    OMNI_CHECK(!NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));

    // Truncated tail: fields decoded before the break stay (best-effort),
    // and a gid whose varint is cut mid-value never becomes a partial number.
    body.clear();
    ProtoFields::AppendVarintField(body, 2, 571);
    ProtoFields::AppendVarintField(body, 3, 0xFFFFFFFFFFFFFFFFull);
    body.resize(body.size() - 3); // cut the gid varint
    OMNI_CHECK(!NetPacketLogic::ParseManifestRequest(body.data(), static_cast<uint32_t>(body.size()), app, depot, gid));
    OMNI_CHECK(depot == 571 && gid == 0);
}

void TestParseProtoHeader() {
    const uint64_t jobSrc = 0x1122334455667788ull;
    const uint64_t jobDst = 0x99AABBCCDDEEFF00ull;
    const std::string name = "ContentServerDirectory.GetManifestRequestCode#1";

    // Fixed64 jobids (the shape the client actually sends).
    std::vector<uint8_t> hdr;
    ProtoFields::AppendFixed64Field(hdr, 10, jobSrc);
    ProtoFields::AppendFixed64Field(hdr, 11, jobDst);
    ProtoFields::AppendBytesField(hdr, 12, Bytes(name));
    uint64_t src = 0, dst = 0;
    std::string decoded;
    NetPacketLogic::ParseProtoHeader(hdr.data(), static_cast<uint32_t>(hdr.size()), src, dst, decoded);
    OMNI_CHECK(src == jobSrc && dst == jobDst && decoded == name);

    // Varint jobids decode too (routing must not depend on the wire choice).
    hdr.clear();
    ProtoFields::AppendVarintField(hdr, 10, 42);
    ProtoFields::AppendVarintField(hdr, 11, 43);
    ProtoFields::AppendBytesField(hdr, 12, Bytes("Player.GetUserStats#1"));
    NetPacketLogic::ParseProtoHeader(hdr.data(), static_cast<uint32_t>(hdr.size()), src, dst, decoded);
    OMNI_CHECK(src == 42 && dst == 43 && decoded == "Player.GetUserStats#1");

    // Empty header: zeros and empty name, no crash.
    NetPacketLogic::ParseProtoHeader(nullptr, 0, src, dst, decoded);
    OMNI_CHECK(src == 0 && dst == 0 && decoded.empty());

    // Truncated tail keeps earlier fields, drops the incomplete one.
    hdr.clear();
    ProtoFields::AppendFixed64Field(hdr, 11, jobDst);
    ProtoFields::AppendBytesField(hdr, 12, Bytes(name));
    hdr.resize(hdr.size() - 5); // cut inside the name payload
    NetPacketLogic::ParseProtoHeader(hdr.data(), static_cast<uint32_t>(hdr.size()), src, dst, decoded);
    OMNI_CHECK(dst == jobDst && decoded.empty());

    // Length-delimited field 10 is NOT a jobid (wire type gate).
    hdr.clear();
    ProtoFields::AppendBytesField(hdr, 10, Bytes("bogus"));
    NetPacketLogic::ParseProtoHeader(hdr.data(), static_cast<uint32_t>(hdr.size()), src, dst, decoded);
    OMNI_CHECK(src == 0);
}

void TestExtractStringKVs() {
    // KV1: struct "rich_presence" { "status"="In Game"; "steam_display"="#Playing" } end
    std::vector<uint8_t> kv;
    auto pushCStr = [&kv](const std::string& s) {
        kv.insert(kv.end(), s.begin(), s.end());
        kv.push_back(0);
    };
    kv.push_back(0x00);
    pushCStr("rich_presence");
    kv.push_back(0x01);
    pushCStr("status");
    pushCStr("In Game");
    kv.push_back(0x01);
    pushCStr("steam_display");
    pushCStr("#Playing");
    kv.push_back(0x08); // inner end
    kv.push_back(0x08); // outer end

    std::vector<std::pair<std::string, std::string>> out;
    NetPacketLogic::ExtractStringKVs(kv.data(), static_cast<uint32_t>(kv.size()), out);
    OMNI_CHECK(out.size() == 2);
    OMNI_CHECK(out[0].first == "status" && out[0].second == "In Game");
    OMNI_CHECK(out[1].first == "steam_display" && out[1].second == "#Playing");

    // Nested struct: name is consumed, inner pairs still surface.
    kv.clear();
    out.clear();
    kv.push_back(0x00);
    pushCStr("outer");
    kv.push_back(0x00);
    pushCStr("inner");
    kv.push_back(0x01);
    pushCStr("k");
    pushCStr("v");
    kv.push_back(0x08);
    kv.push_back(0x08);
    NetPacketLogic::ExtractStringKVs(kv.data(), static_cast<uint32_t>(kv.size()), out);
    OMNI_CHECK(out.size() == 1 && out[0].first == "k" && out[0].second == "v");

    // Unterminated key: pairs decoded so far survive, no overread.
    kv.clear();
    out.clear();
    kv.push_back(0x01);
    pushCStr("done");
    pushCStr("yes");
    kv.push_back(0x01);
    kv.push_back('x'); // no NUL before end
    NetPacketLogic::ExtractStringKVs(kv.data(), static_cast<uint32_t>(kv.size()), out);
    OMNI_CHECK(out.size() == 1 && out[0].first == "done");

    // Unknown type byte stops the walk (binary garbage must not loop).
    kv.clear();
    out.clear();
    kv.push_back(0x01);
    pushCStr("a");
    pushCStr("b");
    kv.push_back(0x7F);
    NetPacketLogic::ExtractStringKVs(kv.data(), static_cast<uint32_t>(kv.size()), out);
    OMNI_CHECK(out.size() == 1);

    // Empty input is a no-op.
    NetPacketLogic::ExtractStringKVs(nullptr, 0, out);
    OMNI_CHECK(out.size() == 1);
}

void TestParseGamesPlayedTopmost() {
    auto gameEntry = [](uint64_t gameId) {
        std::vector<uint8_t> entry;
        ProtoFields::AppendFixed64Field(entry, 2, gameId);
        return entry;
    };
    std::vector<uint8_t> body;
    ProtoFields::AppendBytesField(body, 1, gameEntry(730));
    ProtoFields::AppendBytesField(body, 1, gameEntry(570));
    ProtoFields::AppendBytesField(body, 1, gameEntry(0x100000000ull + 440)); // high bits masked off
    OMNI_CHECK(NetPacketLogic::ParseGamesPlayedTopmost(body.data(), static_cast<uint32_t>(body.size())) == 440);

    // Empty list / empty body -> 0 (client "stopped playing" signal).
    OMNI_CHECK(NetPacketLogic::ParseGamesPlayedTopmost(nullptr, 0) == 0);
    body.clear();
    OMNI_CHECK(NetPacketLogic::ParseGamesPlayedTopmost(body.data(), 0) == 0);

    // Entry without game_id contributes nothing.
    body.clear();
    std::vector<uint8_t> noGame;
    ProtoFields::AppendVarintField(noGame, 1, 12345); // steam_id_gs only
    ProtoFields::AppendBytesField(body, 1, noGame);
    OMNI_CHECK(NetPacketLogic::ParseGamesPlayedTopmost(body.data(), static_cast<uint32_t>(body.size())) == 0);
}

void TestParseRPUploadKVs() {
    std::vector<uint8_t> kvBlob;
    auto pushCStr = [&kvBlob](const std::string& s) {
        kvBlob.insert(kvBlob.end(), s.begin(), s.end());
        kvBlob.push_back(0);
    };
    kvBlob.push_back(0x00);
    pushCStr("rich_presence");
    kvBlob.push_back(0x01);
    pushCStr("param0");
    pushCStr("42");
    kvBlob.push_back(0x08);

    std::vector<uint8_t> body;
    ProtoFields::AppendBytesField(body, 1, kvBlob);
    auto out = NetPacketLogic::ParseRPUploadKVs(body.data(), static_cast<uint32_t>(body.size()));
    OMNI_CHECK(out.size() == 1 && out[0].first == "param0" && out[0].second == "42");

    // Non-bytes field 1 is ignored (wire gate).
    body.clear();
    ProtoFields::AppendVarintField(body, 1, 7);
    out = NetPacketLogic::ParseRPUploadKVs(body.data(), static_cast<uint32_t>(body.size()));
    OMNI_CHECK(out.empty());
}

} // namespace

int main() {
    TestParseManifestRequest();
    TestParseProtoHeader();
    TestExtractStringKVs();
    TestParseGamesPlayedTopmost();
    TestParseRPUploadKVs();
    return 0;
}