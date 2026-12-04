#include "PatternLoader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <spdlog/spdlog.h>
#include <string>
#include <toml++/toml.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

#include "OmniPlatform/OmniEndpoints.h"
#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Metadata/SymbolTable.h"

namespace fs = std::filesystem;

namespace PatternLoader {

namespace {
std::mutex g_patternMutex;
std::unordered_map<std::string, PatternEntry> g_patterns;
std::unordered_map<std::string, uintptr_t> g_resolvedAddresses;

std::string GetTargetModuleName() {
#if defined(OMNI_PLATFORM_WINDOWS)
    return "steamclient64.dll";
#elif defined(OMNI_PLATFORM_MACOS)
    return "steamclient.dylib";
#else
    return "steamclient.so";
#endif
}

// steamui is a separate module with its own hash and RVA namespace; the
// loader must consume signature documents keyed to EACH loaded module.
std::string GetUiModuleName() {
#if defined(OMNI_PLATFORM_WINDOWS)
    return "steamui.dll";
#elif defined(OMNI_PLATFORM_MACOS)
    return "steamui.dylib";
#else
    return "steamui.so";
#endif
}

struct LoadedModule {
    std::string name;
    uintptr_t base = 0;
    std::string hash;
};

LoadedModule ResolveModule(const std::string& name) {
    LoadedModule m;
    m.name = name;
    m.base = OmniPlatform::BinaryParser::GetModuleBase(name);
    std::string modulePath = OmniPlatform::DynamicLibrary::GetLoadedModulePath(name);
    m.hash = !modulePath.empty() ? OmniPlatform::Hash::Sha256File(modulePath) : "";
    spdlog::debug("PatternLoader: ResolveModule {} path='{}' hash={}", name, modulePath,
                  m.hash.empty() ? "(empty)" : m.hash.substr(0, 12));
    return m;
}

// Fat Mach-O dylibs carry one RVA namespace per slice. The loaded slice's
// architecture decides which field applies: mach_header_64 at the module
// base, magic 0xFEEDFACF, cputype at +4 (CPU_TYPE_ARM64 = 0x0100000C).
bool LoadedSliceIsArm64(uintptr_t moduleBase) {
#if defined(OMNI_PLATFORM_MACOS)
    if (moduleBase == 0)
        return false;
    uint32_t magic = 0;
    uint32_t cputype = 0;
    std::memcpy(&magic, reinterpret_cast<const void*>(moduleBase), sizeof(magic));
    if (magic != 0xFEEDFACF)
        return false;
    std::memcpy(&cputype, reinterpret_cast<const void*>(moduleBase + 4), sizeof(cputype));
    return cputype == 0x0100000C;
#else
    (void)moduleBase;
    return false;
#endif
}

std::string NormalizeFunctionName(const std::string& name) {
    if (name == "ConfigStoreGetBinary" || name == "ConfigStore_GetBinary" || name == "LoadDepotDecryptionKey") {
        return "ConfigStore_GetBinary";
    }
    if (name == "IPCProcessMessage" || name == "IPC_ProcessMessage") {
        return "IPCProcessMessage";
    }
    if (name == "BGetCallback" || name == "GetCallback") {
        return "BGetCallback";
    }
    // CUserAppInfo::GetAppDataFromAppInfo has a different calling convention:
    // (this, appId, appInfoKey, bool*) rather than GetOrAddAppData's boolean
    // third argument. Never alias an old signature to this hook: the client
    // dereferences the truncated bool as a string pointer and crashes.
    return name;
}

// Expected-target manifest. Entries double as the resolution wish list that
// drives cache completeness, remote top-up, RVA-cache module attribution and
// export-module selection. Byte patterns are a legacy fallback only: RVAs for
// every client build come from the hash-keyed TOMLs on the data branch, so
// Steam client updates never touch this list - maintain it only when the hook
// surface itself changes (new/removed/renamed hooks).
void RegisterCoreSignatures() {
    const std::string client = GetTargetModuleName();
    const std::string ui = GetUiModuleName();
    RegisterPattern("CheckAppOwnership", client, "", 0);
    RegisterPattern("ConfigStore_GetBinary", client, "", 0);
    RegisterPattern("GetPackageInfo", client, "", 0);
    RegisterPattern("MarkLicenseAsChanged", client, "", 0);
    RegisterPattern("ProcessPendingLicenseUpdates", client, "", 0);
    // CUtlMemoryGrow is deliberately NOT listed: derive defers it and the
    // Package 0 growth path has a malloc fallback. Listing it would keep the
    // completeness predicate permanently false (remote fetch every launch).
    RegisterPattern("BBuildAndAsyncSendFrame", client, "", 0);
    RegisterPattern("RecvPkt", client, "", 0);
    RegisterPattern("OptedInMask", client, "", 0);
    RegisterPattern("SpawnProcess", client, "", 0);
    // CAppInfoCache::GetOrAddAppData - lets the license update pipeline skip
    // injected ids whose appinfo can never resolve (PICS token denials).
    RegisterPattern("GetOrAddAppData", client, "", 0);
    RegisterPattern("IPCProcessMessage", client, "", 0);
    RegisterPattern("FillInAppOverview", ui, "", 0);
#if defined(OMNI_PLATFORM_WINDOWS)
    // SOLE resolution mechanism for the send-frame hook on Windows: MSVC puts
    // the qualified VProf literal in a pointer table, so string-xref derive
    // cannot publish it in the TOML. Keep this one byte pattern until derive
    // gains a pointer-table xref layer (ROADMAP §2.9).
    RegisterPattern("BBuildAndAsyncSendFrame", client, "48 8B C4 55 48 8D 68 A1 48 81 EC C0 00 00 00 48 89 70 18", 0);
#endif
}
std::string GetCacheDirectory() {
    return OmniPlatform::Paths::GetCacheDirectory();
}

// Per-entry module lookup: an RVA is only meaningful against the base of the
// module that owns the function. FillInAppOverview lives in steamui.dll while
// the cache was historically keyed to steamclient64.dll - mixing the two
// produced wild hook addresses after a cache hit.
//
// The load base must come from BinaryParser, not from the DynamicLibrary
// handle: on Windows GetModuleHandle doubles as the base address, but on
// Linux/macOS GetLoadedModule returns an opaque dlopen/dyld handle. Rebasing
// harvested RVAs onto that handle produced wild hook addresses on POSIX.
uintptr_t ModuleBaseFor(const std::string& moduleName) {
    return OmniPlatform::BinaryParser::GetModuleBase(moduleName);
}

std::string CachePathFor(const LoadedModule& client, const LoadedModule& ui) {
    if (client.hash.empty()) {
        return "";
    }
    // The cache must invalidate when EITHER module changes: steamui updates
    // independently of steamclient. Keep the legacy single-hash name when no
    // UI module is present.
    std::string key = client.hash;
    if (!ui.hash.empty()) {
        const std::string combined = client.hash + "|" + ui.hash;
        key = OmniPlatform::Hash::Sha256(std::vector<uint8_t>(combined.begin(), combined.end()));
    }
    return GetCacheDirectory() + "/pattern_" + key + ".cache";
}

std::string CurrentCachePath() {
    return CachePathFor(ResolveModule(GetTargetModuleName()), ResolveModule(GetUiModuleName()));
}

// Binary cache structure v3:
//   Magic(4) + Version(4) + EntryCount(4)
//   Entry := NameLen(2) + Name + ModuleLen(2) + ModuleName + RVA(8)
constexpr uint32_t kPatternCacheMagic = 0x50544348; // "PTCH"
// v2 may contain the unsafe GetAppDataFromAppInfo -> GetOrAddAppData alias.
// Invalidate the complete cache instead of partially trusting a mixed pair.
constexpr uint32_t kPatternCacheVersion = 3;

bool LoadRvaCache(const std::string& cachePath) {
    if (cachePath.empty() || !fs::exists(cachePath)) {
        return false;
    }

    std::ifstream file(cachePath, std::ios::binary);
    if (!file)
        return false;

    uint32_t magic = 0, version = 0, count = 0;
    if (!file.read(reinterpret_cast<char*>(&magic), 4) || !file.read(reinterpret_cast<char*>(&version), 4) ||
        !file.read(reinterpret_cast<char*>(&count), 4)) {
        return false;
    }

    if (magic != kPatternCacheMagic || version != kPatternCacheVersion || count > 500) {
        return false;
    }

    bool loadedAny = false;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t nameLen = 0;
        if (!file.read(reinterpret_cast<char*>(&nameLen), 2) || nameLen == 0 || nameLen > 256) {
            return false;
        }
        std::string name(nameLen, '\0');
        if (!file.read(&name[0], nameLen)) {
            return false;
        }
        uint16_t moduleLen = 0;
        if (!file.read(reinterpret_cast<char*>(&moduleLen), 2) || moduleLen == 0 || moduleLen > 128) {
            return false;
        }
        std::string moduleName(moduleLen, '\0');
        if (!file.read(moduleName.data(), static_cast<std::streamsize>(moduleLen))) {
            return false;
        }
        uint64_t rva = 0;
        if (!file.read(reinterpret_cast<char*>(&rva), 8)) {
            return false;
        }
        if (rva == 0 || rva > (512ull << 20)) {
            spdlog::warn("PatternLoader: Cache entry '{}' has implausible RVA 0x{:X}, discarding cache", name, rva);
            return false;
        }

        // Resolve against the OWNING module's base. A not-yet-loaded module
        // (steamui.dll during early init) stays unresolved for the lazy path
        // instead of being rebased onto the wrong module.
        uintptr_t entryBase = ModuleBaseFor(moduleName);
        if (entryBase == 0) {
            continue;
        }
        uintptr_t addr = entryBase + static_cast<uintptr_t>(rva);
        std::string norm = NormalizeFunctionName(name);
        g_resolvedAddresses[norm] = addr;
        loadedAny = true;
        spdlog::info("PatternLoader: Loaded cached RVA for {} ({}) -> 0x{:X} at {:p}", norm, moduleName, rva,
                     reinterpret_cast<void*>(addr));
    }
    return loadedAny;
}

void SaveRvaCache(const std::string& cachePath) {
    if (cachePath.empty() || g_resolvedAddresses.empty()) {
        return;
    }

    struct PendingEntry {
        std::string name;
        std::string moduleName;
        uint64_t rva;
    };
    std::vector<PendingEntry> entries;
    for (const auto& [name, addr] : g_resolvedAddresses) {
        auto itPat = g_patterns.find(name);
        if (itPat == g_patterns.end()) {
            continue; // never persist an address we cannot attribute to a module
        }
        uintptr_t base = ModuleBaseFor(itPat->second.moduleName);
        if (base == 0 || addr < base) {
            continue;
        }
        // The address must land inside the owning module's text span; a
        // cross-module address (steamui entry applied at the wrong base)
        // would otherwise persist as a plausible-looking pseudo-RVA.
        uintptr_t textStart = 0;
        size_t textSize = 0;
        if (OmniPlatform::BinaryParser::GetModuleTextSection(itPat->second.moduleName, textStart, textSize) &&
            (addr < textStart || addr >= textStart + textSize)) {
            spdlog::warn("PatternLoader: Dropping {} from RVA cache: address outside {} text span", name,
                         itPat->second.moduleName);
            continue;
        }
        entries.push_back({name, itPat->second.moduleName, static_cast<uint64_t>(addr - base)});
    }
    if (entries.empty()) {
        return;
    }

    try {
        fs::create_directories(fs::path(cachePath).parent_path());
    } catch (...) {
    }

    std::ofstream file(cachePath, std::ios::binary | std::ios::trunc);
    if (!file)
        return;
    uint32_t magic = kPatternCacheMagic;
    uint32_t version = kPatternCacheVersion;
    uint32_t count = static_cast<uint32_t>(entries.size());

    file.write(reinterpret_cast<const char*>(&magic), 4);
    file.write(reinterpret_cast<const char*>(&version), 4);
    file.write(reinterpret_cast<const char*>(&count), 4);

    for (const auto& e : entries) {
        uint16_t nameLen = static_cast<uint16_t>(e.name.size());
        uint16_t moduleLen = static_cast<uint16_t>(e.moduleName.size());
        file.write(reinterpret_cast<const char*>(&nameLen), 2);
        file.write(e.name.data(), nameLen);
        file.write(reinterpret_cast<const char*>(&moduleLen), 2);
        file.write(e.moduleName.data(), moduleLen);
        file.write(reinterpret_cast<const char*>(&e.rva), 8);
    }
    spdlog::info("PatternLoader: Saved {} function RVAs to cache {}", count, cachePath);
}

// toml++ exposes a dual API: with exceptions enabled parse() returns a plain
// table, with them disabled it returns a parse_result wrapper carrying
// success state. Normalize both behind std::optional so call sites never
// depend on the build's exception mode.
std::optional<toml::table> ParseTomlDocument(const std::string& source, bool fromFile) {
#if TOML_EXCEPTIONS
    try {
        return fromFile ? std::optional(toml::parse_file(source)) : std::optional(toml::parse(source));
    } catch (...) {
        return std::nullopt;
    }
#else
    toml::parse_result parsed = fromFile ? toml::parse_file(source) : toml::parse(source);
    if (!parsed.succeeded())
        return std::nullopt;
    return std::move(parsed.table());
#endif
}

// Reads one RVA value out of a signature node. harvest_signatures.py and
// derive_signatures.py emit inline tables (`name = { rva = "0x..", source = .. }`),
// while hand-written or legacy documents may use a bare string/integer scalar;
// accept both so a schema drift can never silently drop every entry again.
uint64_t ParseRvaNode(const toml::node& node, bool arm64) {
    const toml::node* valueNode = &node;
    if (auto* table = node.as_table()) {
        // Fat Mach-O documents carry rva (x86_64) plus rva_arm64. Select by
        // loaded slice; a missing architecture field fails closed (0).
        valueNode = table->get(arm64 ? "rva_arm64" : "rva");
        if (!valueNode)
            return 0;
    }
    if (auto text = valueNode->value<std::string>()) {
        try {
            return std::stoull(*text, nullptr, 0);
        } catch (...) {
            return 0;
        }
    }
    if (auto number = valueNode->value<int64_t>()) {
        return static_cast<uint64_t>(*number);
    }
    return 0;
}

// Applies a parsed signature document ([functions] table of name -> rva).
// Entries for registered targets are filtered by module ownership: steamui
// statically links the same WebSocket code and its TOML also publishes e.g.
// BBuildAndAsyncSendFrame; applying that entry at the steamui base would
// silently rebind the steamclient send-path hook to the wrong connection
// object (and poison the RVA cache with a cross-module pseudo-RVA).
// Unregistered names (schema probes, forward-compat entries) apply as before.
size_t ApplyParsedSignatures(const toml::table& parsed, uintptr_t moduleBase, bool arm64,
                             const std::string& moduleName = "") {
    size_t applied = 0;
    if (auto* functions = parsed["functions"].as_table()) {
        for (const auto& [name, node] : *functions) {
            uint64_t rva = ParseRvaNode(node, arm64);
            if (rva == 0 || rva > (512ull << 20))
                continue;
            std::string norm = NormalizeFunctionName(std::string(name));
            auto itPat = g_patterns.find(norm);
            if (itPat != g_patterns.end() && !moduleName.empty() &&
                !SymbolTable::ModuleMatches(itPat->second.moduleName, moduleName)) {
                spdlog::debug("PatternLoader: Skipping {} from {} (owned by {})", norm, moduleName,
                              itPat->second.moduleName);
                continue;
            }
            g_resolvedAddresses[norm] = moduleBase + rva;
            ++applied;
        }
    }
    return applied;
}

bool DeclaresMatchingHash(const toml::table& parsed, const std::string& moduleHash) {
    if (moduleHash.empty())
        return false; // fail-closed: never apply signatures when we could not
                      // hash the loaded module (a wrong-address hook is worse
                      // than a dormant one)
    auto declaredHash = parsed["binary_sha256"].value<std::string>();
    return declaredHash && *declaredHash == moduleHash;
}

// Parse + hash-gate + apply for an in-memory TOML document. Callers inside
// Initialize already hold g_patternMutex; the public wrapper takes the lock.
size_t ApplySignatureDocumentUnlocked(const std::string& tomlText, uintptr_t moduleBase, const std::string& moduleHash,
                                      bool arm64, const std::string& moduleName = "") {
    auto parsed = ParseTomlDocument(tomlText, false);
    if (!parsed || !DeclaresMatchingHash(*parsed, moduleHash))
        return 0;
    return ApplyParsedSignatures(*parsed, moduleBase, arm64, moduleName);
}

// Loads hash-keyed signature TOMLs produced by tools/harvest_signatures.py
// (see .github/workflows/signature-harvest.yml). Each file declares the
// SHA256 of the binary it was harvested from; only matching files apply.
void LoadExternalSignatures(const std::string& signaturesDir, uintptr_t moduleBase, const std::string& moduleHash,
                            bool arm64, const std::string& moduleName) {
    if (moduleBase == 0)
        return;

    std::error_code ec;
    if (!fs::exists(signaturesDir, ec))
        return;

    size_t appliedFiles = 0;
    size_t appliedFunctions = 0;
    // Deployed layout mirrors the repository/CDN (signatures/<platform>/<hash>.toml),
    // so iteration must recurse into platform subdirectories.
    for (const auto& entry : fs::recursive_directory_iterator(signaturesDir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".toml")
            continue;

        auto parsed = ParseTomlDocument(entry.path().string(), true);
        if (!parsed) {
            spdlog::warn("PatternLoader: Skipping malformed signature file {}", entry.path().filename().string());
            continue;
        }

        if (!DeclaresMatchingHash(*parsed, moduleHash))
            continue;

        appliedFunctions += ApplyParsedSignatures(*parsed, moduleBase, arm64, moduleName);
        ++appliedFiles;
    }

    if (appliedFiles > 0) {
        spdlog::info("PatternLoader: Applied {} external signature files ({} functions) from {}", appliedFiles,
                     appliedFunctions, signaturesDir);
    }
}

std::string GetSignaturePlatformDir() {
#if defined(OMNI_PLATFORM_WINDOWS)
    return "windows-x64";
#elif defined(OMNI_PLATFORM_MACOS)
    return "macos-universal";
#else
    return "linux-x64";
#endif
}

// Runtime remote fallback: fetches a fresh signature document from the CDN
// mirrors when local sources cannot resolve every registered target. This is
// what makes Windows pattern breakage self-healing across Steam updates.
void FetchRemoteSignatures(const std::string& moduleHash, uintptr_t moduleBase, bool arm64,
                           const std::string& moduleName) {
    if (moduleHash.empty() || moduleBase == 0)
        return;

    const std::string platformDir = GetSignaturePlatformDir();
    const std::string shortHash = moduleHash.substr(0, 16);

    const char* bases[] = {OmniEndpoints::SignatureDb::kGhProxyBase, OmniEndpoints::SignatureDb::kJsDelivrBase,
                           OmniEndpoints::SignatureDb::kRawBase};
    const char* fileNames[] = {moduleHash.c_str(), shortHash.c_str()};

    for (const char* base : bases) {
        for (const char* fileName : fileNames) {
            std::string url = std::string(base) + "/" + platformDir + "/" + fileName + ".toml";
            auto resp = OmniPlatform::Http::Get(url, 5000);
            if (resp.statusCode != 200 || resp.body.empty())
                continue;

            size_t applied = ApplySignatureDocumentUnlocked(resp.body, moduleBase, moduleHash, arm64, moduleName);
            if (applied > 0) {
                spdlog::info("PatternLoader: Fetched {} signatures from {}", applied, url);
                return;
            }
        }
    }
}

// Runtime symbol-table targets. Keep these aliases in sync with
// tools/harvest_signatures.py (TARGETS), which uses the same matching rules.
struct SymbolTarget {
    const char* canonical;
    std::vector<const char*> aliases;
};

const SymbolTarget kSymbolTargets[] = {
    {"CheckAppOwnership", {"checkappownership"}},
    {"ConfigStore_GetBinary", {"configstore", "getbinary", "loaddepotdecryptionkey"}},
    {"GetPackageInfo", {"getpackageinfo"}},
    {"GetOrAddAppData", {"getoraddappdata"}},
    {"MarkLicenseAsChanged", {"marklicenseaschanged"}},
    {"ProcessPendingLicenseUpdates", {"processpendinglicenseupdates"}},
    {"BBuildAndAsyncSendFrame", {"bbuildandasyncsendframe"}},
    {"RecvPkt", {"recvpkt", "recvpacket"}},
    {"OptedInMask", {"optedinmask"}},
    {"SpawnProcess", {"spawnprocess"}},
    {"FillInAppOverview", {"fillinappoverview"}},
};

// Resolves hook targets directly from the target module's own symbol data -
// the zero-maintenance path for Linux/macOS clients that retain symbols.
// Ambiguous matches (same alias hitting several distinct RVAs) are skipped so
// we never hook a wrong function.
void ResolveViaSymbolTable(const std::string& moduleName, uintptr_t moduleBase) {
    struct MatchState {
        uint64_t rva = 0;
        size_t hits = 0;
        bool ambiguous = false;
    };
    std::map<std::string, MatchState> matches;

    SymbolTable::ForEachFunction(moduleName, [&](const std::string& name, const std::string& demangled, uint64_t rva) {
        const std::string lowerName = SymbolTable::ToLower(name);
        const std::string lowerDemangled = SymbolTable::ToLower(demangled);

        for (const auto& target : kSymbolTargets) {
            for (const auto* alias : target.aliases) {
                if (lowerName.find(alias) == std::string::npos && lowerDemangled.find(alias) == std::string::npos) {
                    continue;
                }
                MatchState& state = matches[target.canonical];
                if (state.hits == 0) {
                    state.rva = rva;
                } else if (state.rva != rva) {
                    state.ambiguous = true;
                }
                ++state.hits;
                break;
            }
        }
        return true;
    });

    for (const auto& [canonical, state] : matches) {
        if (state.ambiguous || state.hits == 0) {
            spdlog::warn("PatternLoader: Symbol table match for {} is ambiguous ({} hits), skipping", canonical,
                         state.hits);
            continue;
        }
        g_resolvedAddresses[NormalizeFunctionName(canonical)] = moduleBase + state.rva;
        spdlog::info("PatternLoader: Resolved {} via runtime symbol table (RVA: 0x{:X})", canonical, state.rva);
    }
}

} // namespace

// True when every registered pattern target already has a resolved address.
// Used to decide whether a cache hit or a signature top-up is sufficient, or
// whether the symbol-table / scan / remote stages still need to run.
bool AllRegisteredTargetsResolved() {
    for (const auto& [name, entry] : g_patterns) {
        // Targets whose module is not loaded (e.g. steamui on a headless
        // Linux host) are optional, not incomplete.
        if (ModuleBaseFor(entry.moduleName) == 0) {
            continue;
        }
        auto it = g_resolvedAddresses.find(name);
        if (it == g_resolvedAddresses.end() || it->second == 0)
            return false;
    }
    return true;
}

size_t ApplySignatureDocumentText(const std::string& tomlText, uintptr_t moduleBase, const std::string& moduleHash,
                                  bool arm64, const std::string& moduleName) {
    std::lock_guard<std::mutex> lock(g_patternMutex);
    return ApplySignatureDocumentUnlocked(tomlText, moduleBase, moduleHash, arm64, moduleName);
}

void Initialize(const std::string& /*unused*/) {
    std::lock_guard<std::mutex> lock(g_patternMutex);
    g_patterns.clear();
    g_resolvedAddresses.clear();

    RegisterCoreSignatures();

    LoadedModule client = ResolveModule(GetTargetModuleName());
    LoadedModule ui = ResolveModule(GetUiModuleName());
    if (client.hash.empty()) {
        // Module missing OR Sha256File failed (locked/inaccessible binary).
        // Without a hash we cannot key the RVA cache nor validate external
        // signatures, and a wrong-address hook is worse than a dormant one.
        spdlog::warn("PatternLoader: Target module {} not hashable, falling back to on-demand pattern scan",
                     client.name);
        return;
    }
    const bool clientArm64 = LoadedSliceIsArm64(client.base);
    const bool uiArm64 = LoadedSliceIsArm64(ui.base);
    const bool hasUi = ui.base != 0 && !ui.hash.empty();

    std::string cacheFile = CachePathFor(client, ui);

    // 1. Check if we already have cached RVAs for this exact binary pair
    if (LoadRvaCache(cacheFile)) {
        spdlog::info("PatternLoader: Hash {} matched, all RVAs loaded from local cache in 0.01ms (Zero Scan)",
                     client.hash);
        // A cache written before a signature drop can lack entries the shipped
        // TOMLs now carry for the same hash; top those up without rescanning.
        LoadExternalSignatures(GetCacheDirectory() + "/signatures", client.base, client.hash, clientArm64, client.name);
        LoadExternalSignatures("signatures", client.base, client.hash, clientArm64, client.name);
        if (hasUi) {
            LoadExternalSignatures(GetCacheDirectory() + "/signatures", ui.base, ui.hash, uiArm64, ui.name);
            LoadExternalSignatures("signatures", ui.base, ui.hash, uiArm64, ui.name);
        }
        if (AllRegisteredTargetsResolved()) {
            return;
        }
        spdlog::info("PatternLoader: cache incomplete for {}, continuing resolution", client.hash);
    }

    // 2. Merge harvested signature TOMLs shipped with the deployment,
    //    keyed to each module's own hash and applied at its own base.
    LoadExternalSignatures(GetCacheDirectory() + "/signatures", client.base, client.hash, clientArm64, client.name);
    LoadExternalSignatures("signatures", client.base, client.hash, clientArm64, client.name);
    if (hasUi) {
        LoadExternalSignatures(GetCacheDirectory() + "/signatures", ui.base, ui.hash, uiArm64, ui.name);
        LoadExternalSignatures("signatures", ui.base, ui.hash, uiArm64, ui.name);
    }

    // 3. Resolve remaining targets from each module's own symbol table
    //    (zero-maintenance path; adapts to any client update automatically)
    ResolveViaSymbolTable(client.name, client.base);
    if (hasUi) {
        ResolveViaSymbolTable(ui.name, ui.base);
    }

    // 4. One-time dynamic pattern scan for whatever is still unresolved.
    //    Runs BEFORE any network access: on a healthy client this resolves
    //    everything locally and no HTTP request is ever issued.
    spdlog::info("PatternLoader: Binary hash changed or new version detected ({}), performing initial pattern scan...",
                 client.hash);
    for (const auto& [name, entry] : g_patterns) {
        if (g_resolvedAddresses.count(name))
            continue;
        if (entry.pattern.empty())
            continue; // manifest-only entry: resolution comes from TOML/exports
        uintptr_t found = OmniPlatform::ByteSearch::FindPatternInModule(entry.moduleName, entry.pattern);
        if (found != 0) {
            uintptr_t finalAddr = found + entry.offset;
            g_resolvedAddresses[name] = finalAddr;
            spdlog::info("PatternLoader: Resolved {} at {:p} (RVA: 0x{:X})", name, reinterpret_cast<void*>(finalAddr),
                         finalAddr - ModuleBaseFor(entry.moduleName));
        } else {
            spdlog::warn("PatternLoader: Failed to find pattern for {} in {}", name, entry.moduleName);
        }
    }

    // 5. Ask the remote signature database only when a registered target in
    //    a LOADED module is still unresolved (e.g. a client update broke the
    //    local data). A size comparison would never fire on POSIX, where the
    //    manifest used to be empty, disabling the self-healing layer there.
    if (!AllRegisteredTargetsResolved()) {
        FetchRemoteSignatures(client.hash, client.base, clientArm64, client.name);
        if (hasUi) {
            FetchRemoteSignatures(ui.hash, ui.base, uiArm64, ui.name);
        }
    }

    // 6. Save resolved RVAs to local cache for instant future launches
    SaveRvaCache(cacheFile);
}

bool RegisterPattern(const std::string& functionName, const std::string& moduleName, const std::string& pattern,
                     int32_t offset) {
    std::string normalized = NormalizeFunctionName(functionName);
    g_patterns[normalized] = PatternEntry{moduleName, pattern, offset};
    return true;
}

uintptr_t GetFunctionAddress(const std::string& functionName) {
    std::lock_guard<std::mutex> lock(g_patternMutex);
    std::string normalized = NormalizeFunctionName(functionName);

    auto itAddr = g_resolvedAddresses.find(normalized);
    if (itAddr != g_resolvedAddresses.end() && itAddr->second != 0) {
        return itAddr->second;
    }

    // Check if the symbol is directly exported by the OWNING module: the
    // pattern entry names it (FillInAppOverview lives in steamui, not
    // steamclient); fall back to the primary client module otherwise.
    auto itPat = g_patterns.find(normalized);
    std::string exportModule = itPat != g_patterns.end() ? itPat->second.moduleName : GetTargetModuleName();
    auto hModule = OmniPlatform::DynamicLibrary::GetLoadedModule(exportModule);
    if (hModule) {
        void* proc = OmniPlatform::DynamicLibrary::GetFunction(hModule, functionName);
        if (proc) {
            uintptr_t addr = reinterpret_cast<uintptr_t>(proc);
            g_resolvedAddresses[normalized] = addr;
            spdlog::info("PatternLoader: Resolved exported symbol {} in {} at {:p}", functionName, exportModule, proc);
            return addr;
        }
    }

    if (itPat == g_patterns.end()) {
        spdlog::warn("PatternLoader: Unknown function name: {}", functionName);
        return 0;
    }

    const auto& entry = itPat->second;
    if (entry.pattern.empty()) {
        spdlog::debug("PatternLoader: {} unresolved (manifest-only entry, no fallback pattern)", normalized);
        return 0;
    }
    uintptr_t found = OmniPlatform::ByteSearch::FindPatternInModule(entry.moduleName, entry.pattern);
    if (found != 0) {
        uintptr_t finalAddr = found + entry.offset;
        g_resolvedAddresses[normalized] = finalAddr;
        SaveRvaCache(CurrentCachePath()); // persist lazy resolutions, otherwise they are re-scanned every launch
        spdlog::info("PatternLoader: Resolved {} via fallback scan at {:p}", normalized,
                     reinterpret_cast<void*>(finalAddr));
        return finalAddr;
    }

    spdlog::warn("PatternLoader: Failed to find pattern for {} in {}", normalized, entry.moduleName);
    return 0;
}

std::vector<std::pair<std::string, uintptr_t>> GetResolvedAddresses() {
    std::lock_guard<std::mutex> lock(g_patternMutex);
    std::vector<std::pair<std::string, uintptr_t>> resolved;
    resolved.reserve(g_resolvedAddresses.size());
    for (const auto& [name, addr] : g_resolvedAddresses) {
        if (addr != 0)
            resolved.emplace_back(name, addr);
    }
    std::sort(resolved.begin(), resolved.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return resolved;
}

} // namespace PatternLoader
