#pragma once

#include <cstdint>

namespace NetPacketWire {
// Validates the complete frame before forming pointers. Kept independent of
// hook installation so malformed input can be tested without Steam.
bool UnpackRaw(const uint8_t* data, uint32_t size, uint32_t& eMsg, const uint8_t*& pHdr, uint32_t& cbHdr,
               const uint8_t*& pBody, uint32_t& cbBody);
} // namespace NetPacketWire
