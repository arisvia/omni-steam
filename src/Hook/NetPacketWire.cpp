#include "NetPacketWire.h"

#include <cstddef>
#include <cstdint>

#include "OmniPlatform/SteamTypes.h"

namespace NetPacketWire {
bool UnpackRaw(const uint8_t* data, uint32_t size, uint32_t& eMsg, const uint8_t*& pHdr, uint32_t& cbHdr,
               const uint8_t*& pBody, uint32_t& cbBody) {
    if (!data || size < sizeof(MsgHdr))
        return false;
    const auto* hdr = reinterpret_cast<const MsgHdr*>(data);
    if (!(hdr->eMsg & kMsgHdrProtoFlag))
        return false;

    eMsg = hdr->eMsg & ~kMsgHdrProtoFlag;
    cbHdr = hdr->headerLength;
    if (cbHdr > size - sizeof(MsgHdr))
        return false;
    const size_t off = sizeof(MsgHdr) + static_cast<size_t>(cbHdr);

    pHdr = data + sizeof(MsgHdr);
    pBody = data + off;
    cbBody = size - static_cast<uint32_t>(off);
    return true;
}
} // namespace NetPacketWire
