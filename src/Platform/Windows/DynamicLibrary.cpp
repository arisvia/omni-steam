#include <windows.h>

#include <cstdint>
#include <cstring>
#include <psapi.h>
#include <string>
#include <tlhelp32.h>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

namespace OmniPlatform {

DynamicLibrary::ModuleHandle DynamicLibrary::Load(const std::string& path) {
    return LoadLibraryA(path.c_str());
}
DynamicLibrary::ModuleHandle DynamicLibrary::GetLoadedModule(const std::string& name) {
    if (name.empty()) {
        return GetModuleHandleA(nullptr);
    }
    HMODULE hMod = GetModuleHandleA(name.c_str());
    if (hMod) {
        return reinterpret_cast<ModuleHandle>(hMod);
    }

    HANDLE hProcess = GetCurrentProcess();
    std::vector<HMODULE> mods(1024);
    DWORD cbNeeded = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!EnumProcessModules(hProcess, mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &cbNeeded)) {
            return nullptr;
        }
        if (cbNeeded <= mods.size() * sizeof(HMODULE)) {
            break;
        }
        mods.resize(cbNeeded / sizeof(HMODULE));
    }
    size_t count = static_cast<size_t>(cbNeeded) / sizeof(HMODULE);
    if (count > mods.size()) {
        count = mods.size();
    }
    char modName[MAX_PATH];
    for (size_t i = 0; i < count; ++i) {
        if (GetModuleBaseNameA(hProcess, mods[i], modName, sizeof(modName))) {
            if (_stricmp(modName, name.c_str()) == 0) {
                return reinterpret_cast<ModuleHandle>(mods[i]);
            }
        }
    }
    return nullptr;
}
std::string DynamicLibrary::GetLoadedModulePath(const std::string& name) {
    return GetModulePath(GetLoadedModule(name));
}
void* DynamicLibrary::GetFunction(ModuleHandle handle, const std::string& name) {
    return handle ? reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name.c_str())) : nullptr;
}

bool DynamicLibrary::Free(ModuleHandle handle) {
    return handle ? FreeLibrary(reinterpret_cast<HMODULE>(handle)) != FALSE : false;
}

std::string DynamicLibrary::GetCurrentDirectoryPath() {
    char buf[MAX_PATH];
    return GetCurrentDirectoryA(MAX_PATH, buf) ? std::string(buf) : "";
}

std::string DynamicLibrary::GetModulePath(ModuleHandle handle) {
    char buf[MAX_PATH];
    return GetModuleFileNameA(reinterpret_cast<HMODULE>(handle), buf, MAX_PATH) ? std::string(buf) : "";
}

uint32_t DynamicLibrary::GetLastErrorCode() {
    return GetLastError();
}

bool Memory::Protect(void* address, size_t size, uint32_t newProtect, uint32_t* oldProtect) {
    DWORD oldP = 0;
    DWORD prot = newProtect ? static_cast<DWORD>(newProtect) : PAGE_EXECUTE_READWRITE;
    BOOL res = VirtualProtect(address, size, prot, &oldP);
    if (oldProtect)
        *oldProtect = oldP;
    return res != FALSE;
}

bool Memory::Read(void* address, void* buffer, size_t size) {
    if (!address || !buffer || size == 0)
        return false;
    SIZE_T readBytes = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, buffer, size, &readBytes) != FALSE;
}

bool Memory::Write(void* address, const void* buffer, size_t size) {
    if (!address || !buffer || size == 0)
        return false;
    SIZE_T writtenBytes = 0;
    DWORD oldProtect = 0;
    VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &oldProtect);
    BOOL res = WriteProcessMemory(GetCurrentProcess(), address, buffer, size, &writtenBytes);
    VirtualProtect(address, size, oldProtect, &oldProtect);
    return res != FALSE;
}

bool BinaryParser::GetModuleTextSection(const std::string& moduleName, uintptr_t& outStart, size_t& outSize) {
    HMODULE hMod = GetModuleHandleA(moduleName.empty() ? nullptr : moduleName.c_str());
    if (!hMod)
        return false;
    MODULEINFO modInfo;
    if (GetModuleInformation(GetCurrentProcess(), hMod, &modInfo, sizeof(modInfo))) {
        outStart = reinterpret_cast<uintptr_t>(modInfo.lpBaseOfDll);
        outSize = modInfo.SizeOfImage;
        return true;
    }
    return false;
}

uintptr_t BinaryParser::GetModuleBase(const std::string& moduleName) {
    return reinterpret_cast<uintptr_t>(GetModuleHandleA(moduleName.empty() ? nullptr : moduleName.c_str()));
}

uint32_t Process::GetCurrentProcessId() {
    return ::GetCurrentProcessId();
}

std::string Process::GetProcessName(uint32_t /*pid*/) {
    return "steam.exe";
}

std::string Process::GetExecutablePath() {
    char buf[MAX_PATH];
    return GetModuleFileNameA(nullptr, buf, MAX_PATH) ? std::string(buf) : "";
}

std::vector<uint32_t> Process::FindProcessIdsByName(const std::string& processName) {
    std::vector<uint32_t> result;
    if (processName.empty())
        return result;

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE)
        return result;

    PROCESSENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Process32First(hSnap, &entry)) {
        do {
            if (_stricmp(entry.szExeFile, processName.c_str()) == 0) {
                result.push_back(entry.th32ProcessID);
            }
        } while (Process32Next(hSnap, &entry));
    }
    CloseHandle(hSnap);
    return result;
}

bool Process::IsProcessRunning(uint32_t pid) {
    if (pid == 0)
        return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return false;
    DWORD exitCode = 0;
    BOOL ok = GetExitCodeProcess(h, &exitCode);
    CloseHandle(h);
    return ok && exitCode == STILL_ACTIVE;
}

void Thread::StartDetached(std::function<void()> task) {
    CreateThread(
        nullptr, 0,
        [](LPVOID param) -> DWORD {
            auto* fn = reinterpret_cast<std::function<void()>*>(param);
            (*fn)();
            delete fn;
            return 0;
        },
        new std::function<void()>(task), 0, nullptr);
}

void Thread::Sleep(uint32_t milliseconds) {
    ::Sleep(milliseconds);
}

} // namespace OmniPlatform
