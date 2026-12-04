#include <CommonCrypto/CommonDigest.h>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

// ponytail: SHA-256 only; no streaming/HMAC is needed here. CommonCrypto lives
// in libSystem (universal), so fat arm64+x86_64 builds need no OpenSSL at all.
// If more digests/HMAC are ever required, add them here rather than reintroducing
// a Homebrew keg dependency that only carries one architecture.
namespace OmniPlatform {

std::string Hash::Sha256(const std::vector<uint8_t>& data) {
    uint8_t hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.data(), static_cast<CC_LONG>(data.size()), hash);
    return Encoding::BytesToHex(hash, sizeof(hash));
}

std::string Hash::Sha256File(const std::string& filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (!file)
        return "";

    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    char buf[4096];
    while (file.read(buf, sizeof(buf))) {
        CC_SHA256_Update(&ctx, buf, static_cast<CC_LONG>(file.gcount()));
    }
    if (file.gcount() > 0) {
        CC_SHA256_Update(&ctx, buf, static_cast<CC_LONG>(file.gcount()));
    }

    uint8_t hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(hash, &ctx);
    return Encoding::BytesToHex(hash, sizeof(hash));
}

} // namespace OmniPlatform
