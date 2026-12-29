#pragma once

#include <cstdint>

namespace NetPacketWire {
// Validates the full frame before forming pointers; hook-free so malformed input is testable.
bool UnpackRaw(const uint8_t* data, uint32_t size, uint32_t& eMsg, const uint8_t*& pHdr, uint32_t& cbHdr,
               const uint8_t*& pBody, uint32_t& cbBody);
} // namespace NetPacketWire
