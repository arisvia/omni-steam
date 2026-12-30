#include "omni_check.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "Utils/Metadata/ProtoFields.h"
#include "Utils/Metadata/StatsResponse.h"

namespace {

std::vector<uint8_t> Varint(uint64_t value) {
    std::vector<uint8_t> out;
    ProtoFields::WriteVarint(out, value);
    return out;
}

// Builds a message body from (fieldNumber, wireValue) varint pairs.
std::vector<uint8_t> MakeMessage(const std::vector<std::pair<uint32_t, uint64_t>>& varintFields) {
    std::vector<uint8_t> body;
    for (const auto& [field, value] : varintFields) {
        ProtoFields::AppendVarintField(body, field, value);
    }
    return body;
}

void TestVarintRoundTrip() {
    const uint64_t cases[] = {0, 1, 127, 128, 300, 0xFFFFFFFFull, 0x123456789ABCDEFull};
    for (uint64_t value : cases) {
        auto encoded = Varint(value);
        const uint8_t* ptr = encoded.data();
        const uint8_t* end = ptr + encoded.size();
        uint64_t decoded = 0;
        OMNI_CHECK(ProtoFields::ReadVarint(ptr, end, decoded));
        OMNI_CHECK(decoded == value);
        OMNI_CHECK(ptr == end);
    }
    std::cout << "[PASS] TestVarintRoundTrip\n";
}

void TestNegativeVarintIsTenBytes() {
    auto encoded = Varint(static_cast<uint64_t>(-1));
    OMNI_CHECK(encoded.size() == 10); // protobuf encodes negative int32/64 as 10-byte varint
    std::cout << "[PASS] TestNegativeVarintIsTenBytes\n";
}

void TestGetVarintAndFixed64() {
    // body: field 2 varint 730, field 4 fixed64 donor
    std::vector<uint8_t> body = MakeMessage({{2, 730}});
    ProtoFields::AppendFixed64Field(body, 4, 0x0110000100001234ull);

    auto appId = ProtoFields::GetVarintField(body.data(), static_cast<uint32_t>(body.size()), 2);
    OMNI_CHECK(appId && *appId == 730);

    uint32_t wire = 0;
    auto donor = ProtoFields::GetScalarField(body.data(), static_cast<uint32_t>(body.size()), 4, &wire);
    OMNI_CHECK(donor && wire == ProtoFields::WireFixed64);
    OMNI_CHECK(*donor == 0x0110000100001234ull);

    OMNI_CHECK(!ProtoFields::GetVarintField(body.data(), static_cast<uint32_t>(body.size()), 9));
    std::cout << "[PASS] TestGetVarintAndFixed64\n";
}

void TestAppendOverrideLastWins() {
    auto body = MakeMessage({{1, 111}});
    ProtoFields::AppendVarintField(body, 1, 222);

    // Reader semantics: the last occurrence of a scalar field wins.
    auto value = ProtoFields::GetVarintField(body.data(), static_cast<uint32_t>(body.size()), 1);
    OMNI_CHECK(value && *value == 222);
    std::cout << "[PASS] TestAppendOverrideLastWins\n";
}

void TestWithoutFields() {
    // stats=4 entries interleaved with scalars that must survive untouched.
    std::vector<uint8_t> body;
    ProtoFields::AppendVarintField(body, 1, 0xAABB); // sha_schema stand-in
    body.push_back(0x22);                            // field 4, wire 2
    ProtoFields::WriteVarint(body, 3);               // length 3
    body.push_back(0xDE);
    body.push_back(0xAD);
    body.push_back(0xBE);
    ProtoFields::AppendVarintField(body, 2, 42); // crc_stats
    body.push_back(0x22);                        // second repeated entry
    ProtoFields::WriteVarint(body, 1);
    body.push_back(0x11);

    auto pruned = ProtoFields::WithoutFields(body.data(), static_cast<uint32_t>(body.size()), std::set<uint32_t>{4});
    OMNI_CHECK(pruned);
    OMNI_CHECK(!ProtoFields::HasField(pruned->data(), static_cast<uint32_t>(pruned->size()), 4));

    auto sha = ProtoFields::GetVarintField(pruned->data(), static_cast<uint32_t>(pruned->size()), 1);
    auto crc = ProtoFields::GetVarintField(pruned->data(), static_cast<uint32_t>(pruned->size()), 2);
    OMNI_CHECK(sha && *sha == 0xAABB);
    OMNI_CHECK(crc && *crc == 42);
    std::cout << "[PASS] TestWithoutFields\n";
}

void TestMalformedInputSafe() {
    const uint8_t truncated[] = {0x08}; // tag without payload
    OMNI_CHECK(!ProtoFields::GetVarintField(truncated, sizeof(truncated), 1));
    OMNI_CHECK(!ProtoFields::HasField(truncated, sizeof(truncated), 1));
    OMNI_CHECK(!ProtoFields::WithoutFields(truncated, sizeof(truncated), std::set<uint32_t>{1}));

    const uint8_t badLength[] = {0x12, 0x40, 0x01}; // len-delimited claiming 64 bytes, only 1 present
    OMNI_CHECK(!ProtoFields::WithoutFields(badLength, sizeof(badLength), std::set<uint32_t>{}));

    OMNI_CHECK(!ProtoFields::GetVarintField(nullptr, 16, 1));
    std::cout << "[PASS] TestMalformedInputSafe\n";
}

void TestSynthesizedGetUserStatsResponse() {
    // Service-method path: Player.GetUserStats#1 answered locally.
    const std::string jobName = "Player.GetUserStats#1";
    const uint64_t jobId = 123456789;
    auto svcPkt = StatsResponse::BuildServiceResponse(jobId, jobName);

    const MsgHdr* mhdr = reinterpret_cast<const MsgHdr*>(svcPkt.data());
    OMNI_CHECK((mhdr->eMsg & kMsgHdrProtoFlag) != 0);
    OMNI_CHECK((mhdr->eMsg & ~kMsgHdrProtoFlag) == k_EMsgServiceMethodResponse);
    OMNI_CHECK(svcPkt.size() == sizeof(MsgHdr) + mhdr->headerLength);

    const uint8_t* hdr = svcPkt.data() + sizeof(MsgHdr);
    uint32_t wire = 0;
    auto targetJobId = ProtoFields::GetScalarField(hdr, mhdr->headerLength, StatsResponse::kHdrFieldJobIdTarget, &wire);
    OMNI_CHECK(targetJobId && *targetJobId == jobId);
    OMNI_CHECK(wire == ProtoFields::WireFixed64);

    auto eresult = ProtoFields::GetVarintField(hdr, mhdr->headerLength, StatsResponse::kHdrFieldEResult);
    OMNI_CHECK(eresult && *eresult == static_cast<uint64_t>(k_EResultFail)); // Fail avoids schema-less crash

    // Legacy path: preserved proto header, rebuilt body.
    const uint64_t gameId = 1086940;
    std::vector<uint8_t> reqHdr;
    ProtoFields::AppendFixed64Field(reqHdr, 10, 42); // jobid_source passthrough
    auto legacyPkt = StatsResponse::BuildLegacyResponse(reqHdr.data(), static_cast<uint32_t>(reqHdr.size()), gameId);

    const MsgHdr* lmhdr = reinterpret_cast<const MsgHdr*>(legacyPkt.data());
    OMNI_CHECK((lmhdr->eMsg & ~kMsgHdrProtoFlag) == k_EMsgClientGetUserStatsResponse);
    OMNI_CHECK(lmhdr->headerLength == reqHdr.size());
    OMNI_CHECK(std::memcmp(legacyPkt.data() + sizeof(MsgHdr), reqHdr.data(), reqHdr.size()) == 0);

    const uint8_t* lbody = legacyPkt.data() + sizeof(MsgHdr) + lmhdr->headerLength;
    const uint32_t lbodyLen = static_cast<uint32_t>(legacyPkt.size() - sizeof(MsgHdr) - lmhdr->headerLength);
    auto parsedGameId = ProtoFields::GetScalarField(lbody, lbodyLen, StatsResponse::kLegacyFieldGameId, &wire);
    OMNI_CHECK(parsedGameId && *parsedGameId == gameId);
    auto parsedEresult = ProtoFields::GetVarintField(lbody, lbodyLen, StatsResponse::kLegacyFieldEResult);
    OMNI_CHECK(parsedEresult && *parsedEresult == static_cast<uint64_t>(k_EResultFail));
    auto parsedCrc = ProtoFields::GetVarintField(lbody, lbodyLen, StatsResponse::kLegacyFieldCrcStats);
    OMNI_CHECK(parsedCrc && *parsedCrc == 0);

    std::cout << "[PASS] TestSynthesizedGetUserStatsResponse\n";
}

void TestWalkerSpansAndMalformed() {
    // field 1 varint 300, field 2 bytes "ab", field 3 fixed64, field 4 fixed32
    std::vector<uint8_t> body = MakeMessage({{1, 300}});
    const uint8_t payload[] = {'a', 'b'};
    ProtoFields::AppendBytesField(body, 2, payload, sizeof(payload));
    ProtoFields::AppendFixed64Field(body, 3, 0x1122334455667788ull);
    ProtoFields::WriteVarint(body, (4u << 3) | ProtoFields::WireFixed32);
    const uint8_t fixed32[] = {1, 2, 3, 4};
    body.insert(body.end(), fixed32, fixed32 + 4);

    ProtoFields::Walker walker(body.data(), static_cast<uint32_t>(body.size()));
    ProtoFields::FieldSpan f;
    OMNI_CHECK(walker.Next(f) && f.field == 1 && f.wire == ProtoFields::WireVarint && f.payloadSize == 300);
    OMNI_CHECK(walker.Next(f) && f.field == 2 && f.wire == ProtoFields::WireLengthDelim && f.payloadSize == 2);
    // payload points past the length varint, at the contents themselves
    OMNI_CHECK(f.payload[0] == 'a' && f.payload[1] == 'b');
    OMNI_CHECK(walker.Next(f) && f.field == 3 && f.wire == ProtoFields::WireFixed64 && f.payloadSize == 8);
    uint64_t v64 = 0;
    std::memcpy(&v64, f.payload, 8);
    OMNI_CHECK(v64 == 0x1122334455667788ull);
    OMNI_CHECK(walker.Next(f) && f.field == 4 && f.wire == ProtoFields::WireFixed32 && f.payloadSize == 4);
    OMNI_CHECK(!walker.Next(f) && !walker.Malformed());

    // Truncated varint payload: walk stops, Malformed() distinguishes it from clean end.
    const uint8_t truncVarint[] = {0x08, 0x80};
    ProtoFields::Walker w2(truncVarint, sizeof(truncVarint));
    OMNI_CHECK(!w2.Next(f) && w2.Malformed());
    // Overlong length-delimited payload.
    const uint8_t overlong[] = {0x12, 0x7F, 0x01};
    ProtoFields::Walker w3(overlong, sizeof(overlong));
    OMNI_CHECK(!w3.Next(f) && w3.Malformed());
    // Unknown wire type 3.
    const uint8_t badWire[] = {0x0B};
    ProtoFields::Walker w4(badWire, sizeof(badWire));
    OMNI_CHECK(!w4.Next(f) && w4.Malformed());
    // Null / empty buffers are clean, not malformed.
    ProtoFields::Walker w5(nullptr, 0);
    OMNI_CHECK(!w5.Next(f) && !w5.Malformed());
    std::cout << "[PASS] TestWalkerSpansAndMalformed\n";
}

} // namespace

int main() {
    std::cout << "Running OmniSteam Stats Proto Tests...\n";
    TestVarintRoundTrip();
    TestNegativeVarintIsTenBytes();
    TestGetVarintAndFixed64();
    TestAppendOverrideLastWins();
    TestWithoutFields();
    TestMalformedInputSafe();
    TestSynthesizedGetUserStatsResponse();
    TestWalkerSpansAndMalformed();
    std::cout << "All StatsProtoTests Passed!\n";
    return 0;
}
