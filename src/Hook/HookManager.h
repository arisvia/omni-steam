#pragma once

#include <string>
#include <utility>
#include <vector>

namespace HookManager {
void InstallHooks();
void UninstallHooks();

// Records actual attach state for the Manager status endpoint (no fake green states).
void SetHookActive(const char* name, bool active);
bool IsHookActive(const char* name);

// All attempted hooks (name, attached), name-sorted for deterministic core_status.json.
std::vector<std::pair<std::string, bool>> GetHookStates();
} // namespace HookManager
