#include "Autostart.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <spdlog/spdlog.h>
#include <string>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

#if defined(OMNI_PLATFORM_WINDOWS)
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace Manager {

namespace {

std::mutex g_autostartMutex;
std::string g_testBackendDir; // empty = native OS backend

#if defined(OMNI_PLATFORM_WINDOWS)
// Only the Windows backend reads the Run key, so this lives inside the same
// guard as its users: a constant defined outside it is unused on the Linux and
// macOS legs, and clang-tidy promotes that to an error via
// WarningsAsErrors: 'clang-diagnostic-*'.
constexpr char kRunValueName[] = "OmniSteamDaemon";
#endif

std::string ResolveExecutable(const std::string& exePath) {
    return exePath.empty() ? OmniPlatform::Process::GetExecutablePath() : exePath;
}

// Quote paths with spaces the way both the Windows Run key and freedesktop
// Exec= expect. Embedded quotes are refused by the caller (never valid in a
// path we produced ourselves).
std::string BuildCommand(const std::string& exePath, uint16_t port) {
    std::string cmd = "\"" + exePath + "\" daemon";
    if (port != 8080) {
        cmd += " " + std::to_string(port);
    }
    return cmd;
}

// Recover the port from an existing command line ("... daemon [port]") so a
// Refresh never silently resets a user-chosen port back to the default.
uint16_t ParseRegisteredPort(const std::string& cmd) {
    const size_t pos = cmd.rfind(" daemon ");
    if (pos == std::string::npos)
        return 8080;
    const std::string tail = cmd.substr(pos + 8);
    if (tail.empty() || tail.size() > 5)
        return 8080;
    uint32_t value = 0;
    for (char c : tail) {
        if (c < '0' || c > '9')
            return 8080;
        value = value * 10 + static_cast<uint32_t>(c - '0');
    }
    return value <= 65535 ? static_cast<uint16_t>(value) : 8080;
}

// ---- test backend: a plain file stands in for the OS entry ---------------

fs::path TestEntryPath() {
    return fs::path(g_testBackendDir) / "omnisteam-autostart.txt";
}

bool TestIsEnabled() {
    std::error_code ec;
    return fs::exists(TestEntryPath(), ec);
}

std::string TestRead() {
    std::ifstream in(TestEntryPath());
    if (!in)
        return "";
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool TestWrite(const std::string& cmd) {
    std::error_code ec;
    fs::create_directories(g_testBackendDir, ec);
    std::ofstream out(TestEntryPath(), std::ios::trunc);
    if (!out)
        return false;
    out << cmd;
    return static_cast<bool>(out);
}

bool TestRemove() {
    std::error_code ec;
    fs::remove(TestEntryPath(), ec);
    return !fs::exists(TestEntryPath(), ec);
}

// ---- native backend ------------------------------------------------------

#if defined(OMNI_PLATFORM_WINDOWS)
constexpr char kRunKeyPath[] = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool NativeIsEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return false;
    const bool present = RegQueryValueExA(hKey, kRunValueName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(hKey);
    return present;
}

std::string NativeRead() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return "";
    std::string result;
    DWORD bufSize = 0;
    DWORD type = REG_SZ;
    if (RegQueryValueExA(hKey, kRunValueName, nullptr, &type, nullptr, &bufSize) == ERROR_SUCCESS && bufSize > 0) {
        std::vector<char> buf(bufSize, '\0');
        if (RegQueryValueExA(hKey, kRunValueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bufSize) ==
            ERROR_SUCCESS) {
            result.assign(buf.data(), strnlen(buf.data(), bufSize));
        }
    }
    RegCloseKey(hKey);
    return result;
}

bool NativeWrite(const std::string& cmd) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, kRunKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) !=
        ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExA(hKey, kRunValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                                   static_cast<DWORD>(cmd.size() + 1));
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS;
}

bool NativeRemove() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegDeleteValueA(hKey, kRunValueName);
    RegCloseKey(hKey);
    // Deleting an already-absent value is success: SetEnabled(false) is idempotent.
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}
#else
constexpr char kDesktopFileName[] = "omnisteam-daemon.desktop";

fs::path DesktopEntryPath() {
    const char* home = std::getenv("HOME");
    if (!home)
        return {};
    return fs::path(home) / ".config" / "autostart" / kDesktopFileName;
}

bool NativeIsEnabled() {
    const fs::path entry = DesktopEntryPath();
    std::error_code ec;
    return !entry.empty() && fs::exists(entry, ec);
}

std::string NativeRead() {
    const fs::path entry = DesktopEntryPath();
    if (entry.empty())
        return "";
    std::ifstream in(entry);
    if (!in)
        return "";
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("Exec=", 0) == 0)
            return line.substr(5);
    }
    return "";
}

bool NativeWrite(const std::string& cmd) {
    const fs::path entry = DesktopEntryPath();
    if (entry.empty())
        return false;
    std::error_code ec;
    fs::create_directories(entry.parent_path(), ec);
    std::ofstream out(entry);
    if (!out)
        return false;
    // Exec= carries the quoted command; freedesktop parsers honor the quotes.
    out << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=OmniSteam Daemon\n"
        << "Exec=" << cmd << "\n"
        << "Hidden=false\n"
        << "X-GNOME-Autostart-enabled=true\n";
    return static_cast<bool>(out);
}

bool NativeRemove() {
    const fs::path entry = DesktopEntryPath();
    if (entry.empty())
        return false;
    std::error_code ec;
    fs::remove(entry, ec);
    return !fs::exists(entry, ec);
}
#endif

bool BackendIsEnabled() {
    return g_testBackendDir.empty() ? NativeIsEnabled() : TestIsEnabled();
}

std::string BackendRead() {
    return g_testBackendDir.empty() ? NativeRead() : TestRead();
}

bool BackendWrite(const std::string& cmd) {
    return g_testBackendDir.empty() ? NativeWrite(cmd) : TestWrite(cmd);
}

bool BackendRemove() {
    return g_testBackendDir.empty() ? NativeRemove() : TestRemove();
}

} // namespace

bool Autostart::IsEnabled() {
    std::lock_guard<std::mutex> lock(g_autostartMutex);
    return BackendIsEnabled();
}

bool Autostart::SetEnabled(bool enabled, uint16_t port, const std::string& exePath) {
    std::lock_guard<std::mutex> lock(g_autostartMutex);
    if (!enabled) {
        const bool ok = BackendRemove();
        spdlog::info("Autostart: login entry {}", ok ? "removed" : "removal FAILED");
        return ok;
    }
    const std::string exe = ResolveExecutable(exePath);
    if (exe.empty() || exe.find('"') != std::string::npos) {
        spdlog::warn("Autostart: cannot register (executable path unresolved or invalid)");
        return false;
    }
    const bool ok = BackendWrite(BuildCommand(exe, port));
    spdlog::info("Autostart: login entry {} for {} (port {})", ok ? "registered" : "registration FAILED", exe, port);
    return ok;
}

void Autostart::Refresh() {
    std::lock_guard<std::mutex> lock(g_autostartMutex);
    // Only refresh an entry the user previously registered; never create one
    // implicitly. Keeps a moved executable working across updates, and keeps
    // the port the user registered with.
    if (!BackendIsEnabled())
        return;
    const std::string exe = ResolveExecutable("");
    if (exe.empty() || exe.find('"') != std::string::npos)
        return;
    BackendWrite(BuildCommand(exe, ParseRegisteredPort(BackendRead())));
}

void Autostart::SetBackendDirectoryForTests(const std::string& dir) {
    std::lock_guard<std::mutex> lock(g_autostartMutex);
    g_testBackendDir = dir;
}

} // namespace Manager