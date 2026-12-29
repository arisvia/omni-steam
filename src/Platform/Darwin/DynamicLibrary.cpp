#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <string>
#include <unistd.h>

#include "OmniPlatform/OmniPlatform.h"
namespace OmniPlatform {

DynamicLibrary::ModuleHandle DynamicLibrary::GetLoadedModule(const std::string& name) {
    // dlopen(RTLD_NOLOAD) matches by RESOLVED PATH, not basename: Steam loads
    // steamclient.dylib by absolute path outside the search paths, so a
    // bare-name query returns NULL even when mapped (run 44258868872).
    // Enumerate dyld images, match basename, NOLOAD the full path for a handle.
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char* image = _dyld_get_image_name(i);
        if (image == nullptr) {
            continue;
        }
        const char* base = std::strrchr(image, '/');
        base = (base != nullptr) ? base + 1 : image;
        if (name == base) {
            return dlopen(image, RTLD_NOLOAD | RTLD_NOW);
        }
    }
    return nullptr;
}

std::string DynamicLibrary::GetLoadedModulePath(const std::string& name) {
    // Recover the on-disk path from the dyld image list by basename: dyld4
    // dlopen handles are opaque (not dladdr-able), untrustworthy for hashing.
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char* image = _dyld_get_image_name(i);
        if (image == nullptr) {
            continue;
        }
        const char* base = std::strrchr(image, '/');
        base = (base != nullptr) ? base + 1 : image;
        if (name == base) {
            return std::string(image);
        }
    }
    return "";
}

void* DynamicLibrary::GetFunction(ModuleHandle handle, const std::string& name) {
    return handle ? dlsym(handle, name.c_str()) : nullptr;
}

std::string DynamicLibrary::GetModulePath(ModuleHandle handle) {
    if (!handle)
        return "";
    // dyld4 handles are not reliably dladdr-able: match the handle (the image's
    // mach_header) against the dyld image list to recover the path for hashing.
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        if (reinterpret_cast<const void*>(_dyld_get_image_header(i)) == handle) {
            const char* image = _dyld_get_image_name(i);
            return image != nullptr ? std::string(image) : "";
        }
    }
    Dl_info info;
    if (dladdr(handle, &info) && info.dli_fname) {
        return std::string(info.dli_fname);
    }
    return "";
}

} // namespace OmniPlatform
