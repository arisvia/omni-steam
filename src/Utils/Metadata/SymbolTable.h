#pragma once
#include <cstdint>
#include <functional>
#include <string>

// Runtime symbol enumeration: the zero-maintenance counterpart to pattern scanning
// where Steam libraries retain symbols (steamclient.so / steamclient.dylib).
namespace SymbolTable {

// Iterates defined function symbols (in-memory metadata; never modifies the process).
//   name      : raw symbol name (mangled where applicable)
//   demangled : best-effort demangled form (equals name when unavailable)
//   rva       : symbol offset from the module base
// Return false from the callback to stop enumeration early.
using SymbolCallback = std::function<bool(const std::string& name, const std::string& demangled, uint64_t rva)>;

bool ForEachFunction(const std::string& moduleName, const SymbolCallback& callback);

// Shared helpers used by the per-platform implementations.
std::string ToLower(std::string value);
bool ModuleMatches(const std::string& modulePath, const std::string& moduleName);

} // namespace SymbolTable
