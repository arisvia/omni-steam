#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace PatternLoader {

struct PatternEntry {
    std::string moduleName;
    std::string pattern;
    int32_t offset = 0;
};

void Initialize(const std::string& patternDir = "");
uintptr_t GetFunctionAddress(const std::string& functionName);
// Cache-only snapshot (no lazy scan), name-sorted; feeds core_status.json anchors.
std::vector<std::pair<std::string, uintptr_t>> GetResolvedAddresses();
bool RegisterPattern(const std::string& functionName, const std::string& moduleName, const std::string& pattern,
                     int32_t offset = 0);
// Applies TOML entries whose binary_sha256 matches moduleHash; returns the count.
// With moduleName, registered targets owned by another module are skipped (steamui
// publishes same-named functions). Shared by remote fetch and schema tests.
size_t ApplySignatureDocumentText(const std::string& tomlText, uintptr_t moduleBase, const std::string& moduleHash,
                                  bool arm64 = false, const std::string& moduleName = "");
} // namespace PatternLoader
