#pragma once

#include <cstdio>
#include <cstdlib>

// NDEBUG strips <cassert>, which would turn every check into a no-op and let
// failures pass silently in Release CI builds (the exact fake-green class of
// bug that once masked PicsTokenTests). This macro stays active in Release and
// prints the exact failing expression before aborting.
#define OMNI_CHECK(cond)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "[FAIL] %s:%d  CHECK(%s)\n", __FILE__, __LINE__, #cond);                              \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (0)

// ---------------------------------------------------------------------------
// Shared RAII / helper utilities for tests.
// ---------------------------------------------------------------------------

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace omni_test_detail {
inline long CurrentProcessId() {
#ifdef _WIN32
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}
} // namespace omni_test_detail

// Per-process unique temp directory: removes stale leftovers from a previous
// failed run, creates the directory, and removes it again on destruction.
class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& name)
        : path_(std::filesystem::temp_directory_path() /
                (name + "_" + std::to_string(omni_test_detail::CurrentProcessId()))) {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// Sets an environment variable for the scope and restores the exact prior
// state on destruction, including the "was unset" state (unset, not empty).
class ScopedEnv {
public:
    ScopedEnv(const std::string& name, const std::string& value) : name_(name) {
        const char* prior = std::getenv(name_.c_str());
        hadPrior_ = prior != nullptr;
        if (hadPrior_)
            prior_ = prior;
        Apply(value.c_str());
    }

    ~ScopedEnv() { Apply(hadPrior_ ? prior_.c_str() : nullptr); }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    // nullptr means "unset". On Windows an empty _putenv_s value deletes the
    // variable, which matches the POSIX unsetenv() semantics.
    void Apply(const char* value) const {
#ifdef _WIN32
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr)
            setenv(name_.c_str(), value, 1);
        else
            unsetenv(name_.c_str());
#endif
    }

    std::string name_;
    std::string prior_;
    bool hadPrior_ = false;
};

// Reads an entire file in binary mode; returns "" when it cannot be opened.
inline std::string ReadTestFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return "";
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
