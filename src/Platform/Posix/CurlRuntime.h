#pragma once

namespace OmniPlatform::CurlRuntime {

// One-time, thread-safe libcurl bootstrap shared by every curl-backed TU in
// the binary (Posix Http backend, manager WebDAV client); false when
// curl_global_init() failed. curl_easy_init() self-initialises lazily but not
// thread-safely, and curl_global_init() must never run twice - hence one
// shared std::once_flag, not per-file copies.
//
// Never paired with curl_global_cleanup(): injected hooks or background
// uploads can still be inside curl_easy_perform() during process teardown.
bool EnsureInitialized();

} // namespace OmniPlatform::CurlRuntime
