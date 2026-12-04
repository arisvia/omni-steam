#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "OmniPlatform/OmniPlatform.h"

namespace fs = std::filesystem;

namespace OmniPlatform {

std::string CredentialStore::GetStoragePath() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::string base = xdg && *xdg
                           ? std::string(xdg) + "/omnisteam/credentials"
                           : (std::getenv("HOME") ? std::string(std::getenv("HOME")) + "/.config/omnisteam/credentials"
                                                  : "/tmp/omnisteam/credentials");
    fs::create_directories(base);
    return base;
}

} // namespace OmniPlatform
