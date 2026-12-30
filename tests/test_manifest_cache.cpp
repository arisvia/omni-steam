// ManifestClient request-code cache regression: positive/negative cache
// semantics, on-disk persistence format (QCRM v1), advisory header count,
// malformed-file rejection, size-cap rewrite and the offline short-circuit
// in FetchManifestRequestCode. No network: every fetch path exercised here
// resolves from cache or is gated before any HTTP request.
//
// The disk loader is one-shot per process (g_diskLoaded), so file-format
// cases run in child invocations of this same binary with a crafted cache.
#include "omni_check.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "OmniPlatform/OmniPlatform.h"

#include "Utils/Config/LuaConfig.h"
#include "Utils/Metadata/ManifestClient.h"

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kMagic = 0x4D524351; // "QCRM"
constexpr uint32_t kVersion = 2;
constexpr size_t kRecSize = 24; // gid(8) + code(8) + epochSec(8)

std::string g_selfPath; // set in main; child modes use it to spawn grandchildren

fs::path CacheFile(const fs::path& cacheDir) {
    return cacheDir / "manifest_request_codes.bin";
}

void WriteRecord(std::ofstream& out, uint64_t gid, uint64_t code, int64_t ageSec = 60) {
    out.write(reinterpret_cast<const char*>(&gid), sizeof(gid));
    out.write(reinterpret_cast<const char*>(&code), sizeof(code));
    const int64_t nowEpoch =
        static_cast<int64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    int64_t epoch = nowEpoch - ageSec;
    out.write(reinterpret_cast<const char*>(&epoch), sizeof(epoch));
}

void WriteHeader(std::ofstream& out, uint32_t magic, uint32_t version, uint32_t count) {
    out.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    out.write(reinterpret_cast<const char*>(&count), sizeof(count));
}

// Re-run this test binary in a child process with OMNISTEAM_CACHE_DIR pointed
// at the crafted cache, so the one-shot disk loader starts from a clean slate.
int RunSelfMode(const std::string& selfPath, const std::string& mode, const fs::path& cacheDir) {
    ScopedEnv env("OMNISTEAM_CACHE_DIR", cacheDir.generic_string());
    // ctest may launch us with a relative POSIX-style path ("./bin/test.exe");
    // cmd.exe rejects that, so hand the child an absolute native path.
    const fs::path self = fs::absolute(selfPath).make_preferred();
    const std::string cmd = "\"" + self.string() + "\" " + mode;
    // Re-running this very test binary in a child is the point of the mode
    // harness; the command line is fully self-built from our own argv[0].
    const int rc = std::system(cmd.c_str()); // NOLINT(bugprone-command-processor)
#ifdef _WIN32
    return rc; // cmd.exe propagates the child's exit code directly
#else
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

void TestStoreAndPositiveLookup() {
    // Zero keys/values are refused: they are the "absent" sentinels.
    ManifestClient::StoreRequestCode(0, 42);
    ManifestClient::StoreRequestCode(42, 0);
    OMNI_CHECK(ManifestClient::GetCachedRequestCode(42) == 0);

    ManifestClient::StoreRequestCode(0x1122334455667788ull, 0x99AABBCCDDEEFF00ull);
    OMNI_CHECK(ManifestClient::GetCachedRequestCode(0x1122334455667788ull) == 0x99AABBCCDDEEFF00ull);
    OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xDEAD) == 0);

    // Overwrite semantics: a refreshed request code MUST replace the previous
    // code for the same GID (newly issued codes have different values, and
    // refusing to overwrite is what kept CDN-rejected stale codes in memory).
    ManifestClient::StoreRequestCode(0x1122334455667788ull, 7);
    OMNI_CHECK(ManifestClient::GetCachedRequestCode(0x1122334455667788ull) == 7);

    // Fetch resolves from the positive cache without touching the network.
    uint64_t code = 0;
    OMNI_CHECK(ManifestClient::FetchManifestRequestCode(0x1122334455667788ull, &code));
    OMNI_CHECK(code == 7);

    // Argument validation on the fetch entry point.
    OMNI_CHECK(!ManifestClient::FetchManifestRequestCode(0, &code));
    OMNI_CHECK(!ManifestClient::FetchManifestRequestCode(123, nullptr));
}

void TestNegativeCacheGatesFetch() {
    const uint64_t gid = 0xFEEDFACEull;
    OMNI_CHECK(!ManifestClient::IsNegativeCached(gid));
    ManifestClient::MarkRequestCodeFailed(gid);
    OMNI_CHECK(ManifestClient::IsNegativeCached(gid));

    // Negative-cached gid: Fetch returns false immediately (no HTTP).
    uint64_t code = 12345;
    OMNI_CHECK(!ManifestClient::FetchManifestRequestCode(gid, &code));
    OMNI_CHECK(code == 0); // out parameter reset even on failure

    // A later success clears the negative mark.
    ManifestClient::StoreRequestCode(gid, 777);
    OMNI_CHECK(!ManifestClient::IsNegativeCached(gid));
    OMNI_CHECK(ManifestClient::FetchManifestRequestCode(gid, &code));
    OMNI_CHECK(code == 777);
}

void TestInvalidateRewritesDisk(const std::string& selfPath) {
    ScopedTempDir cache("omni_manifest_invalidate");
    // Child mode: a fresh process so the disk file is the only source of
    // truth for the assertions - including the grandchild that must not see
    // the dropped entry come back.
    OMNI_CHECK(RunSelfMode(selfPath, "invalidate", cache.path()) == 0);
}

void TestDiskAppendFormat(const std::string& selfPath) {
    ScopedTempDir cache("omni_manifest_append");
    // The rewrite branch serializes the WHOLE in-memory positive cache, so
    // exact byte-count assertions need a fresh process (child mode "append"):
    // earlier in-memory tests would otherwise contribute extra records.
    OMNI_CHECK(RunSelfMode(selfPath, "append", cache.path()) == 0);
}

void TestCraftedFileLoadsBeyondCount(const std::string& selfPath) {
    ScopedTempDir cache("omni_manifest_crafted");
    {
        std::ofstream out(CacheFile(cache.path()), std::ios::binary | std::ios::trunc);
        WriteHeader(out, kMagic, kVersion, 1);
        WriteRecord(out, 0xBB01, 2001);
        WriteRecord(out, 0xBB02, 2002); // beyond declared count: must load
        WriteRecord(out, 0, 5);         // zero gid: skipped
        WriteRecord(out, 9, 0);         // zero code: skipped
        const uint64_t partial = 0xCC03;
        out.write(reinterpret_cast<const char*>(&partial), 8); // truncated tail record
    }
    OMNI_CHECK(RunSelfMode(selfPath, "crafted", cache.path()) == 0);
}

void TestMalformedDiskFileRejected(const std::string& selfPath) {
    ScopedTempDir badMagic("omni_manifest_badmagic");
    {
        std::ofstream out(CacheFile(badMagic.path()), std::ios::binary | std::ios::trunc);
        WriteHeader(out, 0xDEADBEEF, kVersion, 1);
        WriteRecord(out, 0xDD01, 3001);
    }
    OMNI_CHECK(RunSelfMode(selfPath, "badmagic", badMagic.path()) == 0);

    ScopedTempDir badVersion("omni_manifest_badversion");
    {
        std::ofstream out(CacheFile(badVersion.path()), std::ios::binary | std::ios::trunc);
        WriteHeader(out, kMagic, 999, 1);
        WriteRecord(out, 0xDD02, 3002);
    }
    OMNI_CHECK(RunSelfMode(selfPath, "badversion", badVersion.path()) == 0);
}

void TestOversizedFileTriggersRewrite() {
    ScopedTempDir cache("omni_manifest_oversize");
    {
        // File larger than the cap (65536 records): the next append must
        // rewrite from the in-memory map instead of appending forever.
        std::ofstream out(CacheFile(cache.path()), std::ios::binary | std::ios::trunc);
        WriteHeader(out, kMagic, kVersion, 0);
        std::vector<char> padding(65536 * kRecSize + 64, 0);
        out.write(padding.data(), static_cast<std::streamsize>(padding.size()));
    }
    {
        ScopedEnv env("OMNISTEAM_CACHE_DIR", cache.path().generic_string());
        ManifestClient::StoreRequestCode(0xEE01, 4001);
    }
    // Rewrite path serializes the in-memory positive cache (which contains
    // entries from earlier tests in this process); the file must now be a
    // valid QCRM stream no larger than the cap, containing the new record.
    std::string blob = ReadTestFile(CacheFile(cache.path()));
    OMNI_CHECK(blob.size() >= 12 + kRecSize);
    OMNI_CHECK(blob.size() <= 65536 * kRecSize + 12);
    uint32_t magic = 0;
    std::memcpy(&magic, blob.data(), 4);
    OMNI_CHECK(magic == kMagic);
    bool found = false;
    for (size_t off = 12; off + kRecSize <= blob.size(); off += kRecSize) {
        uint64_t gid = 0, code = 0;
        std::memcpy(&gid, blob.data() + off, 8);
        std::memcpy(&code, blob.data() + off + 8, 8);
        if (gid == 0xEE01 && code == 4001) {
            found = true;
        }
    }
    OMNI_CHECK(found);
}

void TestConcurrentStoreIntegrity() {
    ScopedTempDir cache("omni_manifest_concurrent");
    ScopedEnv env("OMNISTEAM_CACHE_DIR", cache.path().generic_string());
    // Parallel writers must never interleave a header rewrite with a raw
    // append (the probe+rewrite+append sequence shares g_cacheMutex).
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([t]() {
            for (int i = 0; i < 50; ++i) {
                const uint64_t gid = 0x50000ull + static_cast<uint64_t>(t * 1000 + i);
                ManifestClient::StoreRequestCode(gid, gid + 7);
            }
        });
    }
    for (auto& w : writers) {
        w.join();
    }
    std::string blob = ReadTestFile(CacheFile(cache.path()));
    OMNI_CHECK(blob.size() >= 12 && (blob.size() - 12) % kRecSize == 0);
    for (int t = 0; t < 4; ++t) {
        for (int i = 0; i < 50; ++i) {
            const uint64_t gid = 0x50000ull + static_cast<uint64_t>(t * 1000 + i);
            OMNI_CHECK(ManifestClient::GetCachedRequestCode(gid) == gid + 7);
        }
    }
}

void TestLuaManifestOverride() {
    ScopedTempDir dir("omni_manifest_lua");
    {
        fs::create_directories(dir.path());
        std::ofstream out(dir.path() / "m.lua", std::ios::trunc);
        out << "setManifestid(3461105, '9876543210')\n";
    }
    LuaConfig::ReloadDirectories(dir.path().generic_string());
    OMNI_CHECK(ManifestClient::QueryManifestIdByDepot(3461105) == "9876543210");
    OMNI_CHECK(ManifestClient::QueryManifestIdByDepot(1).empty());
    LuaConfig::ReloadDirectories(std::vector<std::string>{}); // reset for later suites
}

// Child modes: the parent crafted the disk cache before launching us, and
// OMNISTEAM_CACHE_DIR is inherited. Each returns 0 only when every check holds.
int ChildMode(const std::string& mode) {
    if (mode == "append") {
        // Fresh process: exactly three appends land in an empty cache dir.
        ManifestClient::StoreRequestCode(0xAA01, 1001);
        ManifestClient::StoreRequestCode(0xAA02, 1002);
        ManifestClient::StoreRequestCode(0xAA03, 1003);
        const std::string blob =
            ReadTestFile(fs::path(OmniPlatform::Paths::GetCacheDirectory()) / "manifest_request_codes.bin");
        OMNI_CHECK(blob.size() == 12 + 3 * kRecSize);
        uint32_t magic = 0, version = 0, count = 0;
        std::memcpy(&magic, blob.data(), 4);
        std::memcpy(&version, blob.data() + 4, 4);
        std::memcpy(&count, blob.data() + 8, 4);
        OMNI_CHECK(magic == kMagic && version == kVersion);
        OMNI_CHECK(count == 3); // atomic full rewrite with exact count
        // A fresh reader (grandchild) must drain past the advisory count.
        OMNI_CHECK(RunSelfMode(g_selfPath, "appended", fs::path(OmniPlatform::Paths::GetCacheDirectory())) == 0);
        return 0;
    }
    if (mode == "appended") {
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xAA01) == 1001);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xAA02) == 1002); // beyond header count
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xAA03) == 1003);
        return 0;
    }
    if (mode == "crafted") {
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xBB01) == 2001);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xBB02) == 2002);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(9) == 0);      // zero-code record skipped
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC03) == 0); // truncated tail dropped
        uint64_t code = 0;
        OMNI_CHECK(ManifestClient::FetchManifestRequestCode(0xBB02, &code) && code == 2002);
        return 0;
    }
    if (mode == "badmagic") {
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xDD01) == 0);
        return 0;
    }
    if (mode == "badversion") {
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xDD02) == 0);
        return 0;
    }
    if (mode == "invalidate") {
        // The append-only file is the trap this guards: dropping only the
        // in-memory entry would let every later process read the stale code
        // back off disk, which is how one rejected code was replayed hundreds
        // of times. Invalidate must rewrite the file, not append to it.
        ManifestClient::StoreRequestCode(0xCC01, 3001);
        ManifestClient::StoreRequestCode(0xCC02, 3002);
        ManifestClient::StoreRequestCode(0xCC03, 3003);

        ManifestClient::InvalidateRequestCode(0xCC02);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC02) == 0);
        // Neighbours must survive - a rewrite, not a truncate.
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC01) == 3001);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC03) == 3003);

        // Unknown and zero GIDs are no-ops, not a file rewrite.
        ManifestClient::InvalidateRequestCode(0xDEADBEEF);
        ManifestClient::InvalidateRequestCode(0);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC01) == 3001);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC03) == 3003);

        // The decisive check: a FRESH process must not see the dropped entry.
        OMNI_CHECK(RunSelfMode(g_selfPath, "invalidated", fs::path(OmniPlatform::Paths::GetCacheDirectory())) == 0);
        return 0;
    }
    if (mode == "invalidated") {
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC02) == 0);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC01) == 3001);
        OMNI_CHECK(ManifestClient::GetCachedRequestCode(0xCC03) == 3003);
        return 0;
    }
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    g_selfPath = argv[0];
    if (argc > 1) {
        try {
            return ChildMode(argv[1]);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[FAIL] child mode exception: %s\n", e.what());
            return 1;
        }
    }
    try {
        // Sandbox the disk cache for the whole parent run: appends from the
        // in-memory tests must never touch the user's real cache directory.
        ScopedTempDir cache("omni_manifest_parent");
        ScopedEnv env("OMNISTEAM_CACHE_DIR", cache.path().generic_string());

        TestStoreAndPositiveLookup();
        TestNegativeCacheGatesFetch();
        TestInvalidateRewritesDisk(g_selfPath);
        TestDiskAppendFormat(g_selfPath);
        TestCraftedFileLoadsBeyondCount(g_selfPath);
        TestMalformedDiskFileRejected(g_selfPath);
        TestOversizedFileTriggersRewrite();
        TestConcurrentStoreIntegrity();
        TestLuaManifestOverride();
    } catch (const std::exception& e) {
        // A throwing helper is a test failure, never a silent terminate.
        std::fprintf(stderr, "[FAIL] unexpected exception: %s\n", e.what());
        return 1;
    }
    return 0;
}