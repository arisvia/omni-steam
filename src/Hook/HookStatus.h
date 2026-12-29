#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace HookStatus {

// Live-client evidence for the layouts hooks write (AppOwnership 0x24/0x28,
// CNetPacket +0x10/+0x18): "hook attached" does not prove an offset - a wrong
// field write is silent. Counters turn layout drift into a reported mismatch.
//   observed: real client-filled struct/packet reached the hook
//   matched:  fields decoded at OUR offsets made sense
// matched == 0 with observed > 0 is the drift signature.
struct LayoutProbes {
    uint64_t ownershipObserved = 0;
    uint64_t ownershipMatched = 0;
    uint64_t packetObserved = 0;
    uint64_t packetMatched = 0;
};

// Lock-free: called on the client's hot paths (license check, packet receive).
void RecordOwnershipProbe(bool coherent);
void RecordPacketProbe(bool coherent);
LayoutProbes SnapshotLayoutProbes();

// Pure serialization (no I/O, no global state) so smoke tests can exercise it.
// Legacy Manager keys (CheckAppOwnership / ConfigStore_GetBinary / IPCProcessMessage)
// are always emitted, even when never attempted, so older Manager builds keep
// parsing the document.
std::string BuildCoreStatusJson(uint32_t pid, const std::string& version, const std::string& commit,
                                const std::string& targetModule, size_t luaCount, int64_t timestamp,
                                const std::vector<std::pair<std::string, bool>>& hooks,
                                const std::vector<std::pair<std::string, uintptr_t>>& anchors,
                                const LayoutProbes& layout = {});

} // namespace HookStatus