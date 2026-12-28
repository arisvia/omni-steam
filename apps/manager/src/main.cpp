#include "Autostart.h"
#include "CloudSaveManager.h"
#include "ConfigManager.h"
#include "CoreInstaller.h"
#include "DaemonService.h"
#include "DenuvoImporter.h"
#include "DepotKeyStore.h"
#include "Doctor.h"
#include "ScriptManager.h"
#include "SteamApi.h"
#include "WebDavClient.h"
#include "WebServer.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <spdlog/spdlog.h>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(OMNI_PLATFORM_WINDOWS)
#include <windows.h>

#include <shellapi.h>
#endif

#include "OmniPlatform/OmniBuildInfo.h"
#include "OmniPlatform/OmniPlatform.h"

namespace Log {
void Init(const std::string& componentName = "omnisteam_core");
}

int main(int argc, char* argv[]) {
    Log::Init("omnisteam_manager");

    // Self-register manager executable path so Core can find and wake it up detached
    std::string currentExe = OmniPlatform::Process::GetExecutablePath();
    if (!currentExe.empty()) {
        OmniPlatform::Paths::RegisterManagerExecutablePath(currentExe);
        // Refresh the user-level autostart entry only if one is already registered (never creates it)
        Manager::DaemonService::RefreshAutostart();
    }

    if (argc > 1) {
        std::string cmd = argv[1];

        // 1. Help & Usage
        if (cmd == "--help" || cmd == "-h" || cmd == "help") {
            std::cout << "\n======================================================\n";
            std::cout << " OmniSteam Manager CLI (v" << OMNISTEAM_VERSION << ")\n";
            std::cout << "======================================================\n";
            std::cout << "Usage: omnisteam [command] [options]\n\n";
            std::cout << "Commands:\n";
            std::cout << "  (no args)             Start Web Dashboard (default port 8080)\n";
            std::cout << "  [port]                Start Web Dashboard on specified port\n";
            std::cout << "  doctor                Run comprehensive system health check\n";
            std::cout << "  core-status           Inspect Steam hook attachment and PID\n";
            std::cout << "  install-core [--nightly]  Install hook DLL/SO to Steam folder\n";
            std::cout << "  uninstall-core        Remove hook DLL/SO from Steam folder\n";
            std::cout << "  search <query>        Search Steam Store games and get AppIDs\n";
            std::cout << "  unlock <appid>        Unlock game & all DLCs, resolve keys & generate Lua\n";
            std::cout << "  open <appid>          Trigger Steam install flow (steam://install) for an unlocked game\n";
            std::cout << "  list                  List all unlocked games and script status\n";
            std::cout << "  toggle <appid> [0|1]  Enable (1) or Disable (0) an unlocked game\n";
            std::cout << "  remove <appid>        Remove an unlocked game Lua script\n";
            std::cout << "  import-ticket <file>  Import Denuvo binary ticket (.bin / .txt)\n";
            std::cout << "  backup [appid]        Backup game saves to configured WebDAV / local repository\n";
            std::cout << "                        Options: --silent, --if-stale <seconds> (silent only: skip if a\n";
            std::cout << "                        successful backup happened within the window)\n";
            std::cout << "  restore <appid>       Restore game saves from WebDAV\n";
            std::cout << "  daemon [port]         Run background daemon (WebServer + event processor)\n";
            std::cout << "  autostart <on|off|status>  Manage the start-daemon-at-login entry\n";
            std::cout << "======================================================\n\n";
            return 0;
        }

        // 1.1 Daemon Subcommand
        if (cmd == "daemon") {
            uint16_t port = 8080;
            if (argc > 2) {
                try {
                    port = static_cast<uint16_t>(std::stoul(argv[2]));
                } catch (...) {
                }
            }
            Manager::DepotKeyStore::Initialize();
            Manager::DepotKeyStore::ScopedShutdown depotKeyGuard; // joins the refresh on any return path
            return Manager::DaemonService::RunDaemon(port);
        }

        // 1.2 Autostart Subcommand (headless parity with dashboard / tray toggle)
        if (cmd == "autostart") {
            const std::string action = argc > 2 ? argv[2] : "status";
            if (action == "status") {
                std::cout << "[OmniSteam] Autostart: " << (Manager::Autostart::IsEnabled() ? "enabled" : "disabled")
                          << "\n";
                return 0;
            }
            if (action != "on" && action != "off") {
                std::cerr << " [ERROR] Usage: omnisteam autostart <on|off|status>\n";
                return 1;
            }
            uint16_t port = 8080;
            if (argc > 3) {
                try {
                    port = static_cast<uint16_t>(std::stoul(argv[3]));
                } catch (...) {
                }
            }
            const bool ok = Manager::Autostart::SetEnabled(action == "on", port);
            std::cout << (ok ? " [SUCCESS] Autostart " : " [FAILED] Autostart ")
                      << (action == "on" ? "registered.\n" : "removed.\n");
            return ok ? 0 : 1;
        }

        // 2. Doctor Diagnostics
        if (cmd == "doctor" || cmd == "diagnose" || cmd == "check") {
            Manager::DepotKeyStore::Initialize();
            Manager::DepotKeyStore::ScopedShutdown depotKeyGuard; // joins the refresh on any return path
            auto report = Manager::Doctor::RunDiagnostics();
            Manager::Doctor::PrintReport(report);
            return report.overallHealthy ? 0 : 1;
        }

        // 3. Core Management
        if (cmd == "open" && argc > 2) {
            // steam://install/<id> makes the client adopt an already-licensed
            // app into its library install flow (manifest bootstrap) - required
            // for unlocked games that have never been installed before.
            try {
                uint32_t appId = static_cast<uint32_t>(std::stoul(argv[2]));
                if (appId == 0) {
                    std::cout << " [FAILED] Invalid AppID.\n";
                    return 1;
                }
                std::string uri = "steam://install/" + std::to_string(appId);
                std::cout << "[OmniSteam] Opening " << uri << " ...\n";
#if defined(OMNI_PLATFORM_WINDOWS)
                HINSTANCE result = ShellExecuteA(nullptr, "open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                bool ok = reinterpret_cast<INT_PTR>(result) > 32;
#elif defined(OMNI_PLATFORM_MACOS)
                std::string cmdLine = "open \"" + uri + "\"";
                bool ok = std::system(cmdLine.c_str()) == 0;
#else
                std::string cmdLine = "xdg-open \"" + uri + "\"";
                bool ok = std::system(cmdLine.c_str()) == 0;
#endif
                std::cout << (ok ? " [SUCCESS] Steam install dialog requested. Confirm the download in the client.\n"
                                 : " [FAILED] Could not launch the URI handler. Is Steam running?\n");
                return ok ? 0 : 1;
            } catch (...) {
                std::cout << " [FAILED] Invalid AppID format.\n";
                return 1;
            }
        }

        if (cmd == "install-core") {
            std::string channel = (argc > 2 && std::string(argv[2]) == "--nightly") ? "nightly" : "release";
            std::cout << "[OmniSteam] Installing Core (" << channel << ") to Steam directory...\n";
            auto res = Manager::CoreInstaller::InstallCore(channel);
            std::cout << (res.success ? " [SUCCESS] " : " [FAILED] ") << res.message << "\n";
            return res.success ? 0 : 1;
        }

        if (cmd == "uninstall-core") {
            std::cout << "[OmniSteam] Uninstalling Core from Steam directory...\n";
            bool ok = Manager::CoreInstaller::UninstallCore();
            std::cout << (ok ? " [SUCCESS] Core uninstalled.\n" : " [NOTICE] No Core files found to remove.\n");
            return 0;
        }

        if (cmd == "core-status") {
            auto s = Manager::CoreInstaller::GetStatus();
            std::cout << "\n======================================================\n";
            std::cout << " OmniSteam Core Status (CLI v" << OMNISTEAM_VERSION << ")\n";
            std::cout << "======================================================\n";
            std::cout << " Steam Path:  " << s.steamInstallPath << "\n";
            std::cout << " Installed:   " << (s.installed ? "YES" : "NO") << "\n";
            std::cout << " Live Hook:   " << (s.active ? "ACTIVE (Hooked)" : "INACTIVE / NOT RUNNING") << "\n";
            if (s.active) {
                std::cout << " Steam PID:   " << s.livePid << "\n";
                std::cout << " Target Mod:  " << s.targetModule << "\n";
            }
            std::cout << "======================================================\n\n";
            return 0;
        }

        // 4. Search Steam Store
        if (cmd == "search" && argc > 2) {
            std::string query = argv[2];
            std::cout << "[OmniSteam] Searching Steam Store for '" << query << "'...\n";
            auto results = Manager::SteamApi::SearchStore(query);
            if (results.empty()) {
                std::cout << " [NOTICE] No matching games found.\n";
                return 0;
            }
            std::cout << "\nFound " << results.size() << " results:\n";
            for (const auto& item : results) {
                std::cout << "  AppID: " << item.appId << "\t| " << item.name << "\n";
            }
            std::cout << "\nTo unlock, run: omnisteam unlock <AppID>\n\n";
            return 0;
        }

        // 5. Unlock Game directly
        if (cmd == "unlock" && argc > 2) {
            Manager::DepotKeyStore::Initialize();
            Manager::DepotKeyStore::ScopedShutdown depotKeyGuard; // joins the refresh on any return path
            uint32_t appId = 0;
            std::string inputArg = argv[2];
            bool isNumeric = !inputArg.empty() && std::all_of(inputArg.begin(), inputArg.end(), ::isdigit);
            if (isNumeric) {
                try {
                    appId = static_cast<uint32_t>(std::stoul(inputArg));
                } catch (...) {
                }
            } else {
                std::cout << "[OmniSteam] Searching Steam Store for '" << inputArg << "'...\n";
                auto results = Manager::SteamApi::SearchStore(inputArg);
                if (!results.empty()) {
                    appId = results[0].appId;
                    std::cout << "[OmniSteam] Auto-matched to: " << results[0].name << " (AppID: " << appId << ")\n";
                } else {
                    std::cerr << " [ERROR] No matching games found for query: " << inputArg << "\n";
                    return 1;
                }
            }

            if (appId == 0) {
                std::cerr << " [ERROR] Invalid AppID or empty query.\n";
                return 1;
            }
            std::cout << "[OmniSteam] Querying metadata and DLCs for AppID " << appId << "...\n";
            auto details = Manager::SteamApi::GetAppDetails(appId);
            Manager::UnlockGameSpec spec;
            spec.appId = appId;
            spec.gameName = details.isSuccess ? details.name : ("App " + std::to_string(appId));
            if (details.isSuccess) {
                spec.dlcAppIds = details.dlcAppIds;
            }

            // Resolve the base game and every DLC from their own official
            // depot lists. DLC AppIDs are not necessarily DepotIDs.
            std::vector<uint32_t> targetDepotIds;
            auto appendOwnedDepots = [&targetDepotIds, &spec, appId](uint32_t ownerAppId) {
                std::set<uint32_t> uniqueDepots;
                for (const auto& d : Manager::SteamApi::GetAppDepots(ownerAppId)) {
                    if (!d.isShared && uniqueDepots.insert(d.depotId).second) {
                        targetDepotIds.push_back(d.depotId);
                        uint32_t dlcOwner = d.dlcAppId != 0 ? d.dlcAppId : ownerAppId;
                        if (dlcOwner != appId) {
                            spec.depotOwners[d.depotId] = dlcOwner;
                        }
                    }
                }
            };
            appendOwnedDepots(appId);
            for (uint32_t dlcAppId : spec.dlcAppIds) {
                appendOwnedDepots(dlcAppId);
            }
            auto keys = Manager::DepotKeyStore::FindKeysForUnlock(appId, {}, targetDepotIds);

            for (const auto& kv : keys) {
                spec.depotKeys[kv.first] = kv.second;
            }
            bool saved = Manager::ScriptManager::SaveGameUnlock(spec);
            if (saved) {
                std::cout << " [SUCCESS] Unlocked " << spec.gameName << " (AppID: " << appId << ")\n";
                std::cout << "           - Included DLCs: " << spec.dlcAppIds.size() << "\n";
                std::cout << "           - Depot Keys:    " << spec.depotKeys.size() << " loaded\n";
                std::cout << "           - Hot-Reload:    Dispatched to Steam\n\n";
                return 0;
            } else {
                std::cerr << " [FAILED] Could not write Lua script for AppID " << appId << "\n";
                return 1;
            }
        }

        // 6. List Unlocked Games
        if (cmd == "list" || cmd == "list-unlocked" || cmd == "scripts") {
            auto scripts = Manager::ScriptManager::ListScripts();
            std::cout << "\n======================================================\n";
            std::cout << " OmniSteam Unlocked Games (" << scripts.size() << " total)\n";
            std::cout << "======================================================\n";
            if (scripts.empty()) {
                std::cout << " (No unlocked games found in config/lua directory)\n";
            } else {
                for (const auto& s : scripts) {
                    std::cout << " [" << (s.enabled ? "ACTIVE" : "DISABLED") << "]\t"
                              << "AppID: " << s.primaryAppId << "\t"
                              << "| " << s.title << " (" << s.fileName << ")\n";
                }
            }
            std::cout << "======================================================\n\n";
            return 0;
        }

        // 7. Toggle Script
        if (cmd == "toggle" && argc > 2) {
            std::string target = argv[2];
            bool enableState = true;
            if (argc > 3) {
                std::string st = argv[3];
                enableState = (st == "1" || st == "true" || st == "on" || st == "enable");
            }

            auto scripts = Manager::ScriptManager::ListScripts();
            bool found = false;
            for (const auto& s : scripts) {
                if (std::to_string(s.primaryAppId) == target || s.fileName == target ||
                    s.fileName == (target + ".lua") || s.fileName == (target + ".lua.bak")) {
                    bool ok = Manager::ScriptManager::ToggleScript(s.fullPath, enableState);
                    std::cout << (ok ? " [SUCCESS] " : " [FAILED] ") << (enableState ? "Enabled " : "Disabled ")
                              << s.title << "\n";
                    found = true;
                    break;
                }
            }
            if (!found) {
                std::cerr << " [ERROR] Could not find script matching: " << target << "\n";
                return 1;
            }
            return 0;
        }

        // 8. Remove Script
        if ((cmd == "remove" || cmd == "delete" || cmd == "rm") && argc > 2) {
            std::string target = argv[2];
            auto scripts = Manager::ScriptManager::ListScripts();
            bool found = false;
            for (const auto& s : scripts) {
                if (std::to_string(s.primaryAppId) == target || s.fileName == target ||
                    s.fileName == (target + ".lua") || s.fileName == (target + ".lua.bak")) {
                    bool ok = Manager::ScriptManager::DeleteScript(s.fullPath);
                    std::cout << (ok ? " [SUCCESS] " : " [FAILED] ") << "Removed " << s.title << " (" << s.fileName
                              << ")\n";
                    found = true;
                    break;
                }
            }
            if (!found) {
                std::cerr << " [ERROR] Could not find script matching: " << target << "\n";
                return 1;
            }
            return 0;
        }

        // 9. Denuvo Ticket Import
        if (cmd == "import-ticket" && argc > 2) {
            Manager::DepotKeyStore::Initialize();
            Manager::DepotKeyStore::ScopedShutdown depotKeyGuard; // joins the refresh on any return path
            std::string ticketPath = argv[2];
            std::cout << "[OmniSteam] Importing Denuvo ticket from " << ticketPath << "...\n";
            std::ifstream in(ticketPath, std::ios::binary);
            if (!in) {
                std::cerr << " [ERROR] Could not open file: " << ticketPath << "\n";
                return 1;
            }
            std::string payload((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto res = Manager::DenuvoImporter::ImportFromPayload(payload, ticketPath);
            if (res.success) {
                std::cout << " [SUCCESS] " << res.message << "\n";
                std::cout << " Game:        " << res.gameName << " (AppID: " << res.appId << ")\n";
                std::cout << " DLCs:        " << res.dlcCount << " unlocked\n";
                std::cout << " Depot Keys:  " << res.resolvedDepotKeysCount << " loaded\n";
                if (!res.missingDepots.empty()) {
                    std::cout << " [NOTICE] " << res.missingDepots.size() << " depot keys missing in local database.\n";
                }
                return 0;
            } else {
                std::cerr << " [FAILED] " << res.message << "\n";
                return 1;
            }
        }

        // 10. Backup Saves
        if (cmd == "backup") {
            bool silent = false;
            uint32_t targetAppId = 0;
            long ifStaleSeconds = 0; // --if-stale <seconds>: skip if a recent backup succeeded within the window
            for (int i = 2; i < argc; ++i) {
                std::string arg = argv[i];
                if (arg == "--silent" || arg == "-s") {
                    silent = true;
                } else if (arg == "--if-stale") {
                    if (i + 1 < argc) {
                        try {
                            ifStaleSeconds = std::stol(argv[++i]);
                        } catch (...) {
                            ifStaleSeconds = 0;
                        }
                    }
                } else if (targetAppId == 0) {
                    try {
                        targetAppId = static_cast<uint32_t>(std::stoul(arg));
                    } catch (...) {
                    }
                }
            }

            auto config = Manager::ConfigManager::ReadConfig();
            bool hasWebDav = config.cloudEnabled && !config.webdavServerUrl.empty();
            if (!hasWebDav) {
                if (!silent) {
                    std::cout << "[OmniSteam] WebDAV is not configured or disabled. Falling back to local versioned "
                                 "snapshot repository.\n";
                }
            }
            Manager::WebDavConfig webdav = Manager::WebDavConfigFromDto(config);
            if (!hasWebDav)
                webdav.serverUrl.clear(); // disabled cloud: local snapshot path, not a silent upload
            if (targetAppId != 0) {
                if (!Manager::SavePathResolver::IsCloudSyncEnabled(targetAppId)) {
                    if (!silent) {
                        std::cout << "[OmniSteam] Cloud save is disabled for AppID " << targetAppId
                                  << " in Steam properties.\n";
                    }
                    return 0;
                }
                // --if-stale (silent hook fallback channel only): dedupe against a backup the daemon
                // event channel may have already completed for this game exit.
                if (silent && ifStaleSeconds > 0) {
                    auto status = Manager::CloudSaveManager::GetSyncStatus(targetAppId);
                    if (status && status->action == "backup" && status->status == "success") {
                        std::tm tmBuf{};
                        std::istringstream ts(status->timestamp); // YYYYMMDD_HHMMSS (GetCurrentTimestamp)
                        ts >> std::get_time(&tmBuf, "%Y%m%d_%H%M%S");
                        if (!ts.fail()) {
                            std::time_t backupTime = std::mktime(&tmBuf); // local time, matches GetCurrentTimestamp
                            if (backupTime != static_cast<std::time_t>(-1)) {
                                std::time_t now = std::time(nullptr);
                                double ageSeconds = std::difftime(now, backupTime);
                                if (ageSeconds >= 0 && ageSeconds < static_cast<double>(ifStaleSeconds)) {
                                    spdlog::info("Skipping backup for AppID {}: last successful backup {}s ago "
                                                 "(--if-stale {}s)",
                                                 targetAppId, static_cast<long>(ageSeconds), ifStaleSeconds);
                                    return 0;
                                }
                            }
                        }
                    }
                }
                if (!silent) {
                    std::cout << "[OmniSteam] Backing up saves for AppID " << targetAppId
                              << (hasWebDav ? " to WebDAV...\n" : " to local snapshot...\n");
                }
                bool ok = Manager::CloudSaveManager::BackupAppSaves(targetAppId, webdav);
                if (!silent) {
                    std::cout << (ok ? " [SUCCESS] Backup completed.\n" : " [FAILED] Backup failed.\n");
                }
                return ok ? 0 : 1;
            } else {
                if (!silent) {
                    std::cout << "[OmniSteam] Backing up saves for all unlocked games to WebDAV...\n";
                }
                auto scripts = Manager::ScriptManager::ListScripts();
                int okCount = 0;
                for (const auto& s : scripts) {
                    if (s.primaryAppId != 0 && Manager::SavePathResolver::IsCloudSyncEnabled(s.primaryAppId)) {
                        if (Manager::CloudSaveManager::BackupAppSaves(s.primaryAppId, webdav)) {
                            if (!silent) {
                                std::cout << "  [OK] " << s.title << " (AppID: " << s.primaryAppId << ")\n";
                            }
                            okCount++;
                        }
                    }
                }
                if (!silent) {
                    std::cout << "[OmniSteam] Batch backup finished: " << okCount << " succeeded.\n";
                }
                return 0;
            }
        }

        // 11. Restore Saves
        if (cmd == "restore" && argc > 2) {
            uint32_t appId = 0;
            try {
                appId = static_cast<uint32_t>(std::stoul(argv[2]));
            } catch (...) {
                std::cerr << " [ERROR] Invalid AppID: " << argv[2] << "\n";
                return 1;
            }
            auto config = Manager::ConfigManager::ReadConfig();
            if (!config.cloudEnabled || config.webdavServerUrl.empty()) {
                std::cerr << " [ERROR] Cloud save is not configured or disabled.\n";
                return 1;
            }
            Manager::WebDavConfig webdav = Manager::WebDavConfigFromDto(config);
            std::cout << "[OmniSteam] Restoring saves for AppID " << appId << " from WebDAV...\n";
            bool ok = Manager::CloudSaveManager::RestoreAppSaves(appId, webdav);
            std::cout << (ok ? " [SUCCESS] Restore completed.\n" : " [FAILED] Restore failed.\n");
            return ok ? 0 : 1;
        }
    }

    spdlog::info("Starting OmniSteam standalone CLI application...");

    // Initialize depot keys (may load the local cache and refresh from CDN)
    Manager::DepotKeyStore::Initialize();
    // Joins the background refresh on every return path below, including the
    // early return when the port cannot be bound.
    Manager::DepotKeyStore::ScopedShutdown depotKeyGuard;

    uint16_t port = 8080;
    if (argc > 1) {
        try {
            port = static_cast<uint16_t>(std::stoi(argv[1]));
        } catch (...) {
        }
    }

    if (!Manager::WebServer::Start("127.0.0.1", port)) {
        spdlog::error("Failed to bind WebServer on port {}", port);
        return 1;
    }
    // Default dashboard mode also consumes <cache>/events/game_exit/*.json
    Manager::DaemonService::StartEventPolling();

    std::cout << "\n======================================================\n";
    std::cout << " [OmniSteam] Manager Dashboard Ready! (v" << OMNISTEAM_VERSION << ")\n";
    std::cout << " -> Open your browser: http://127.0.0.1:" << port << "\n";
    std::cout << "======================================================\n\n";

    // Keep alive until terminate
    while (Manager::WebServer::IsRunning()) {
        OmniPlatform::Thread::Sleep(1000);
    }
    Manager::DaemonService::StopEventPolling();

    return 0;
}
