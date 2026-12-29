#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Pure CM-packet logic, free of hooks/trampolines/file state so parsers and body
// rewrites are regression-testable without Steam (NetPacketWire precedent).
namespace NetPacketLogic {

// CMsgClientServiceMethodCallFromClient.GetManifestRequestCode: app_id=1, depot_id=2,
// manifest_gid=3 (varint). False unless depot and gid are present and non-zero.
bool ParseManifestRequest(const uint8_t* pBody, uint32_t cbBody, uint32_t& appId, uint32_t& depotId,
                          uint64_t& manifestId);

// CM proto header: jobid_source=10, jobid_target=11 (varint or fixed64),
// target_job_name=12 (bytes). Best-effort: a truncated tail keeps decoded fields.
void ParseProtoHeader(const uint8_t* pHdr, uint32_t cbHdr, uint64_t& jobidSource, uint64_t& jobidTarget,
                      std::string& targetJobName);

// Steam binary KV1: 0x00 struct-start, 0x01 string KV, 0x08 struct-end.
// Malformed input stops the walk, keeping pairs decoded so far.
void ExtractStringKVs(const uint8_t* data, uint32_t size, std::vector<std::pair<std::string, std::string>>& out);

// CMsgClientGamesPlayed.games_played (repeated, field 1): the topmost game
// is the tail of the vector, mirroring Steam's banner logic. 0 when absent.
uint32_t ParseGamesPlayedTopmost(const uint8_t* pBody, uint32_t cbBody);

// CMsgClientRichPresenceUpload.rich_presence_kv = 1 (bytes, KV1 blob).
std::vector<std::pair<std::string, std::string>> ParseRPUploadKVs(const uint8_t* pBody, uint32_t cbBody);

} // namespace NetPacketLogic