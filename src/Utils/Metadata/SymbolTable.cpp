#include "SymbolTable.h"

#include <algorithm>
#include <cctype>
#include <string>

#include "OmniPlatform/OmniPlatform.h"

namespace SymbolTable {

namespace {
std::string BaseName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}
} // namespace

std::string ToLower(std::string value) {
    return OmniPlatform::Encoding::ToLower(value);
}

bool ModuleMatches(const std::string& modulePath, const std::string& moduleName) {
    std::string candidate = ToLower(BaseName(modulePath));
    std::string target = ToLower(BaseName(moduleName));
    return candidate == target;
}

} // namespace SymbolTable
