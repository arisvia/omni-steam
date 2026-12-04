#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace OmniPlatform {

std::string CredentialStore::GetStoragePath() {
    const char* home = std::getenv("HOME");
    std::string base =
        home ? std::string(home) + "/Library/Application Support/OmniSteam/Credentials" : "/tmp/omnisteam/credentials";
    fs::create_directories(base);
    return base;
}

} // namespace OmniPlatform
