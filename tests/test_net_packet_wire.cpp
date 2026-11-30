#include "omni_check.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "OmniPlatform/SteamTypes.h"

#include "Hook/NetPacketWire.h"

int main() {
    MsgHdr header{};
    header.eMsg = k_EMsgServiceMethodResponse | kMsgHdrProtoFlag;
    header.headerLength = 2;
    std::vector<uint8_t> packet(sizeof(MsgHdr) + 2, 0);
    std::memcpy(packet.data(), &header, sizeof(header));

    uint32_t eMsg = 0, headerSize = 0, bodySize = 0;
    const uint8_t* headerData = nullptr;
    const uint8_t* bodyData = nullptr;
    OMNI_CHECK(NetPacketWire::UnpackRaw(packet.data(), static_cast<uint32_t>(packet.size()), eMsg, headerData,
                                        headerSize, bodyData, bodySize));
    OMNI_CHECK(eMsg == k_EMsgServiceMethodResponse);
    OMNI_CHECK(headerData == packet.data() + sizeof(MsgHdr));
    OMNI_CHECK(bodyData == packet.data() + sizeof(MsgHdr) + 2);
    OMNI_CHECK(bodySize == 0);

    // Regression: the old uint32_t addition wrapped to zero and accepted this.
    auto* mutableHeader = reinterpret_cast<MsgHdr*>(packet.data());
    mutableHeader->headerLength = 0xFFFFFFF8u;
    OMNI_CHECK(!NetPacketWire::UnpackRaw(packet.data(), static_cast<uint32_t>(packet.size()), eMsg, headerData,
                                         headerSize, bodyData, bodySize));
    mutableHeader->headerLength = 0xFFFFFFFFu;
    OMNI_CHECK(!NetPacketWire::UnpackRaw(packet.data(), static_cast<uint32_t>(packet.size()), eMsg, headerData,
                                         headerSize, bodyData, bodySize));
    OMNI_CHECK(!NetPacketWire::UnpackRaw(nullptr, 0, eMsg, headerData, headerSize, bodyData, bodySize));
    OMNI_CHECK(
        !NetPacketWire::UnpackRaw(packet.data(), sizeof(MsgHdr) - 1, eMsg, headerData, headerSize, bodyData, bodySize));
    mutableHeader->eMsg = k_EMsgServiceMethodResponse;
    OMNI_CHECK(!NetPacketWire::UnpackRaw(packet.data(), static_cast<uint32_t>(packet.size()), eMsg, headerData,
                                         headerSize, bodyData, bodySize));
    return 0;
}
