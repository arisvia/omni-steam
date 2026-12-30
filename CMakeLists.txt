cmake_minimum_required(VERSION 3.20)

if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
if(POLICY CMP0194)
    cmake_policy(SET CMP0194 NEW)
endif()

project(OmniSteam VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Canonical architecture macros (see AGENTS.md conventions).
# OmniSteam targets 64-bit platforms only: the Steam client itself is 64-bit on
# every supported OS, and the hook payloads assume 8-byte pointers throughout.
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR
        "OmniSteam requires a 64-bit target (x86_64 or arm64); 32-bit builds are not supported. "
        "Remove -m32 / i386 toolchain flags from your configure line.")
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
    add_compile_definitions(OMNI_ARCH_ARM64)
else()
    add_compile_definitions(OMNI_ARCH_X64)
endif()

if(MSVC)
    add_compile_options(/utf-8)
endif()

if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Stamped on every build rather than only at configure time, so incremental
# builds after `git commit` do not embed a stale commit hash.
find_package(Git QUIET)
set(OMNISTEAM_BUILD_INFO_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/OmniPlatform/OmniBuildInfo.h")
set(OMNISTEAM_UPDATE_BUILD_INFO_ARGS
    -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
    -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
    -DTEMPLATE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/OmniBuildInfo.h.in
    -DOUTPUT=${OMNISTEAM_BUILD_INFO_HEADER}
    -DPROJECT_VERSION=${PROJECT_VERSION}
    -DPROJECT_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    -DPROJECT_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    -DPROJECT_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)
execute_process(
    COMMAND ${CMAKE_COMMAND} ${OMNISTEAM_UPDATE_BUILD_INFO_ARGS}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdateBuildInfo.cmake
    RESULT_VARIABLE BUILD_INFO_INIT_RESULT
)
if(NOT BUILD_INFO_INIT_RESULT EQUAL 0)
    message(FATAL_ERROR "Initial OmniBuildInfo.h generation failed (exit ${BUILD_INFO_INIT_RESULT})")
endif()

add_custom_target(omnisteam_build_info ALL
    COMMAND ${CMAKE_COMMAND} ${OMNISTEAM_UPDATE_BUILD_INFO_ARGS}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdateBuildInfo.cmake
    COMMENT "Checking Git commit for OmniBuildInfo.h"
    VERBATIM
)
include_directories("${CMAKE_CURRENT_BINARY_DIR}/generated")
# MinGW: statically link the GCC runtime so executables do not depend on
# libstdc++-6 / libgcc_s_seh / libwinpthread DLLs being on PATH at load
# time (ctest and bare invocation both failed with 0xc0000135 otherwise).
if(MINGW)
    add_link_options(-static -static-libgcc -static-libstdc++)
endif()

# Helper function to apply strict diagnostics only to first-party targets,
# preventing third-party FetchContent libraries (capstone, lua, etc.) from flooding logs.
function(omni_apply_strict_warnings target_name)
    if(NOT MSVC)
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wshadow)
    endif()
endfunction()

# Project Options
option(ENABLE_LOGGING "Enable debug logging" ON)
option(BUILD_TESTS "Build verification test suite" ON)
# Fetch Dependencies
include(FetchContent)

# 1. tomlplusplus
FetchContent_Declare(
    tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_SHALLOW    TRUE
    GIT_TAG        30172438cee64926dc41fdd9c11fb3ba5b2ba9de # v3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

# 2. spdlog (v1.15.3 bundles fmt 11 with full AppleClang Xcode 15/16 C++20 consteval support)
FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_SHALLOW    TRUE
    GIT_TAG        6fa36017cfd5731d617e1a934f0e5ea9c4445b13 # v1.15.3
)
FetchContent_GetProperties(spdlog)
if(NOT spdlog_POPULATED)
    FetchContent_Populate(spdlog)
    add_library(spdlog INTERFACE)
    add_library(spdlog::spdlog ALIAS spdlog)
    add_library(spdlog::spdlog_header_only ALIAS spdlog)
    target_include_directories(spdlog INTERFACE "${spdlog_SOURCE_DIR}/include")
endif()
# 3. Modern Capstone 5.0.1 (CMake 3.31+ / 4.x compatible, supports x86/x64/ARM64)
FetchContent_Declare(
    capstone
    GIT_REPOSITORY https://github.com/capstone-engine/capstone.git
    GIT_SHALLOW    TRUE
    GIT_TAG        097c04d9413c59a58b00d4d1c8d5dc0ac158ffaa # 5.0.1
)
set(CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "" FORCE)
set(CAPSTONE_X86_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_ARM_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_ARM64_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTOOL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(capstone)
if(TARGET capstone)
    target_compile_options(capstone PRIVATE -w)
endif()

# 4. funchook (Build directly with Capstone 5.0 without legacy Capstone 4.0.2 download)
FetchContent_Declare(
    funchook_src
    GIT_REPOSITORY https://github.com/kubo/funchook.git
    GIT_SHALLOW    TRUE
    GIT_TAG        88388db3c69e16c1560fee65c6857d75f5ce6fd5 # v1.1.3
)
FetchContent_GetProperties(funchook_src)
if(NOT funchook_src_POPULATED)
    FetchContent_Populate(funchook_src)
    
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/funchook_include")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/funchook_config.h" "${CMAKE_CURRENT_BINARY_DIR}/funchook_include/config.h" COPYONLY)

    set(FUNCHOOK_SOURCES
        "${funchook_src_SOURCE_DIR}/src/funchook.c"
        "${funchook_src_SOURCE_DIR}/src/disasm_capstone.c"
    )
    if(WIN32)
        list(APPEND FUNCHOOK_SOURCES "${funchook_src_SOURCE_DIR}/src/funchook_windows.c")
    else()
        list(APPEND FUNCHOOK_SOURCES "${funchook_src_SOURCE_DIR}/src/funchook_unix.c")
    endif()

    # Universal macOS builds need BOTH disassembler backends: funchook picks
    # its backend per host processor at configure time, which would leave the
    # non-host slice of a fat dylib without trampoline support. Compile each
    # ISA backend as an object library pinned to its own -arch and merge the
    # objects into the archive (ld selects the right slice per object).
    set(OMNI_OSX_UNIVERSAL FALSE)
    if(APPLE AND CMAKE_OSX_ARCHITECTURES MATCHES "arm64" AND CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
        set(OMNI_OSX_UNIVERSAL TRUE)
    endif()

    if(OMNI_OSX_UNIVERSAL)
        set(FUNCHOOK_BACKEND_OBJECTS "")
        foreach(omni_arch IN ITEMS arm64 x86_64)
            if(omni_arch STREQUAL "arm64")
                set(omni_backend "${funchook_src_SOURCE_DIR}/src/funchook_arm64.c")
            else()
                set(omni_backend "${funchook_src_SOURCE_DIR}/src/funchook_x86.c")
            endif()
            set(omni_obj_target funchook_${omni_arch}_obj)
            add_library(${omni_obj_target} OBJECT "${omni_backend}")
            set_property(TARGET ${omni_obj_target} PROPERTY OSX_ARCHITECTURES "${omni_arch}")
            target_compile_options(${omni_obj_target} PRIVATE -w)
            target_include_directories(${omni_obj_target} SYSTEM PRIVATE
                "${funchook_src_SOURCE_DIR}/include"
                "${capstone_SOURCE_DIR}/include"
            )
            target_include_directories(${omni_obj_target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/funchook_include")
            list(APPEND FUNCHOOK_BACKEND_OBJECTS $<TARGET_OBJECTS:${omni_obj_target}>)
        endforeach()
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
        list(APPEND FUNCHOOK_SOURCES "${funchook_src_SOURCE_DIR}/src/funchook_arm64.c")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm|ARM")
        list(APPEND FUNCHOOK_SOURCES "${funchook_src_SOURCE_DIR}/src/funchook_arm.c")
    else()
        list(APPEND FUNCHOOK_SOURCES "${funchook_src_SOURCE_DIR}/src/funchook_x86.c")
    endif()

    add_library(funchook STATIC ${FUNCHOOK_SOURCES} ${FUNCHOOK_BACKEND_OBJECTS})
    target_compile_options(funchook PRIVATE -w)
    target_include_directories(funchook SYSTEM PUBLIC 
        "${funchook_src_SOURCE_DIR}/include"
        "${capstone_SOURCE_DIR}/include"
    )
    target_include_directories(funchook PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/funchook_include")
    if(WIN32)
        target_link_libraries(funchook PRIVATE capstone psapi)
    else()
        target_link_libraries(funchook PRIVATE capstone)
    endif()
endif()
# 5. Lua 5.4 (Clean single-compilation unit without duplicate onelua.c symbols)
find_package(Lua QUIET)
if(LUA_FOUND)
    set(LUA_LIB_TARGET ${LUA_LIBRARIES})
    set(LUA_INC_DIR ${LUA_INCLUDE_DIR})
else()
    FetchContent_Declare(
        lua_source
        GIT_REPOSITORY https://github.com/lua/lua.git
        GIT_SHALLOW    TRUE
        GIT_TAG        1ab3208a1fceb12fca8f24ba57d6e13c5bff15e3 # v5.4.7
    )
    FetchContent_GetProperties(lua_source)
    if(NOT lua_source_POPULATED)
        FetchContent_Populate(lua_source)
        file(GLOB LUA_SOURCES "${lua_source_SOURCE_DIR}/*.c")
        # Exclude CLI executables and the amalgamation onelua.c to prevent LNK4006 duplicate symbol warnings
        list(REMOVE_ITEM LUA_SOURCES 
            "${lua_source_SOURCE_DIR}/lua.c" 
            "${lua_source_SOURCE_DIR}/luac.c" 
            "${lua_source_SOURCE_DIR}/onelua.c"
        )
        add_library(lua_static STATIC ${LUA_SOURCES})
        target_compile_options(lua_static PRIVATE -w)
        target_include_directories(lua_static SYSTEM PUBLIC "${lua_source_SOURCE_DIR}")
        if(UNIX)
            target_compile_definitions(lua_static PRIVATE LUA_USE_POSIX)
        endif()
        set(LUA_LIB_TARGET lua_static)
        set(LUA_INC_DIR "${lua_source_SOURCE_DIR}")
    endif()
endif()

if(WIN32)
    add_compile_definitions(OMNI_PLATFORM_WINDOWS)
    set(PLATFORM_LIBS winhttp bcrypt ws2_32 psapi)
elseif(APPLE)
    # Missing until 2026-11-17: without this macro the core built on macOS had
    # NO constructor (main.cpp guards) and every OMNI_PLATFORM_MACOS branch
    # fell through to Linux behavior - the dylib loaded but stayed inert.
    add_compile_definitions(OMNI_PLATFORM_MACOS)
    # SHA-256 uses CommonCrypto (libSystem, universal); HTTP uses the SDK's
    # universal libcurl stub. No OpenSSL is linked on macOS, so fat
    # arm64+x86_64 builds never see Homebrew's single-arch libcrypto
    # ("_EVP_sha256 not found for architecture x86_64").
    find_package(CURL REQUIRED)
    find_package(Threads REQUIRED)
    set(PLATFORM_LIBS CURL::libcurl Threads::Threads ${CMAKE_DL_LIBS})
else()
    add_compile_definitions(OMNI_PLATFORM_LINUX)
    # No OpenSSL: the core's only digest need is SHA-256, which
    # src/Platform/Linux/Hash.cpp implements in-house. Linking OpenSSL was
    # doubly fatal - dynamic 1.1 from the bullseye toolchain unresolved on the
    # 3.x host (the preload killed even /usr/bin/env, run 44251540185), and
    # OPENSSL_USE_STATIC_LIBS drags non-PIC libz.a into the shared object
    # (R_X86_64_PC32 against z_errmsg). libcurl keeps TLS for HTTP.
    find_package(CURL REQUIRED)
    find_package(Threads REQUIRED)
    set(PLATFORM_LIBS CURL::libcurl Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${LUA_INC_DIR}
)

# ---------------------------------------------------------------------------
# OmniPlatform Library
# ---------------------------------------------------------------------------
set(OMNIPLATFORM_COMMON_SOURCES
    src/Platform/Common/Log.cpp
    src/Platform/Common/OmniPaths.cpp
    src/Platform/Common/Encoding.cpp
    src/Platform/Common/JsonField.cpp
    src/Platform/Common/Detour.cpp
    src/Platform/Common/ByteSearch.cpp
)

if(WIN32)
    set(OMNIPLATFORM_SOURCES
        ${OMNIPLATFORM_COMMON_SOURCES}
        src/Platform/Windows/DynamicLibrary.cpp
        src/Platform/Windows/WindowsUtils.cpp
    )
elseif(APPLE)
    set(OMNIPLATFORM_SOURCES
        ${OMNIPLATFORM_COMMON_SOURCES}
        src/Platform/Darwin/DynamicLibrary.cpp
        src/Platform/Darwin/BinaryParser.cpp
        src/Platform/Darwin/DirectoryWatch.cpp
        src/Platform/Posix/HttpCurl.cpp
        src/Platform/Posix/CurlRuntime.cpp
        src/Platform/Darwin/Hash.cpp
        src/Platform/Darwin/Process.cpp
        src/Platform/Darwin/CredentialStore.cpp
        src/Platform/Common/CredentialStore.cpp
    )
else()
    set(OMNIPLATFORM_SOURCES
        ${OMNIPLATFORM_COMMON_SOURCES}
        src/Platform/Linux/DynamicLibrary.cpp
        src/Platform/Linux/BinaryParser.cpp
        src/Platform/Linux/DirectoryWatch.cpp
        src/Platform/Posix/HttpCurl.cpp
        src/Platform/Posix/CurlRuntime.cpp
        src/Platform/Linux/Hash.cpp
        src/Platform/Linux/Process.cpp
        src/Platform/Linux/CredentialStore.cpp
        src/Platform/Common/CredentialStore.cpp
    )
endif()

add_library(OmniPlatform STATIC ${OMNIPLATFORM_SOURCES})
omni_apply_strict_warnings(OmniPlatform)
target_link_libraries(OmniPlatform PUBLIC
    funchook
    spdlog::spdlog_header_only
    ${PLATFORM_LIBS}
)
# ---------------------------------------------------------------------------
# Core OmniSteam Target (DLL / Shared Library)
# ---------------------------------------------------------------------------
# SymbolTable has exactly one platform backend per build; shared between the
# core target and any test target that compiles PatternLoader.cpp.
set(SYMBOLTABLE_SOURCES src/Utils/Metadata/SymbolTable.cpp)
if(WIN32)
    list(APPEND SYMBOLTABLE_SOURCES src/Utils/Metadata/SymbolTableWindows.cpp)
elseif(APPLE)
    list(APPEND SYMBOLTABLE_SOURCES src/Utils/Metadata/SymbolTableDarwin.cpp)
else()
    list(APPEND SYMBOLTABLE_SOURCES src/Utils/Metadata/SymbolTableLinux.cpp)
endif()

set(OMNISTEAM_SOURCES
    src/main.cpp
    src/Utils/Config/Config.cpp
    src/Utils/Config/LuaConfig.cpp
    src/Utils/Metadata/DlcStore.cpp
    src/Utils/Metadata/ManifestClient.cpp
    src/Utils/Metadata/PatternLoader.cpp
    src/Utils/Metadata/PicsTokenInjector.cpp
    src/Utils/Metadata/StatsClient.cpp
    ${SYMBOLTABLE_SOURCES}
    src/Utils/Tickets/LegacyCDKey.cpp
    src/Utils/Tickets/AppTicket.cpp
    src/Utils/Tickets/EticketClient.cpp
    src/Utils/Security/AntiCheatGuard.cpp
    src/Utils/Process/ProcessInjector.cpp
    src/Hook/HookManager.cpp
    src/Hook/HookStatus.cpp
    src/Hook/Hooks_CallBack.cpp
    src/Hook/Hooks_IPC.cpp
    src/Hook/Hooks_Decryption.cpp
    src/Hook/Hooks_Manifest.cpp
    src/Hook/Hooks_Misc.cpp
    src/Hook/Hooks_NetPacket.cpp
    src/Hook/Hooks_Package.cpp
    src/Hook/Hooks_SteamUI.cpp
    src/Hook/NetPacketWire.cpp
    src/Hook/NetPacketLogic.cpp
)
if(APPLE)
    # Compiled directly into the core (not via the OmniPlatform static lib):
    # the __DATA,__interpose section must land in the final dylib, and static
    # archives drop unreferenced object files.
    list(APPEND OMNISTEAM_SOURCES src/Platform/Darwin/SpawnInterpose.cpp)
endif()
add_library(omnisteam_core SHARED ${OMNISTEAM_SOURCES})
add_dependencies(omnisteam_core omnisteam_build_info)
omni_apply_strict_warnings(omnisteam_core)
set_target_properties(omnisteam_core PROPERTIES
    OUTPUT_NAME "omnisteam"
    PREFIX "lib"
    ARCHIVE_OUTPUT_NAME "omnisteam"
    IMPORT_PREFIX "lib"
)

target_link_libraries(omnisteam_core PRIVATE
    OmniPlatform
    tomlplusplus::tomlplusplus
    ${LUA_LIB_TARGET}
    spdlog::spdlog_header_only
    ${PLATFORM_LIBS}
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # SteamRT steamrt3c is Debian 11 (glibc 2.31) based; a host-built core
    # references newer glibc/libstdc++ symbols and ld.so silently skips the
    # preload inside the container. Static C++ runtime plus a bullseye
    # toolchain build keeps the .so loadable under the runtime's glibc.
    target_link_options(omnisteam_core PRIVATE -static-libstdc++ -static-libgcc)
endif()

if(ENABLE_LOGGING)
    target_compile_definitions(omnisteam_core PRIVATE OMNI_LOGGING_ENABLED)
    target_compile_definitions(OmniPlatform PRIVATE OMNI_LOGGING_ENABLED)
endif()
# Windows proxy DLLs for seamless launch.
#
# dwmapi.dll is the default entry point: SteamUI.dll and bin\vgui2_s.dll both
# STATICALLY import it, so the loader resolves it during UI bring-up - before
# steamclient64.dll is mapped, which is exactly the window the core needs to
# hash the target module and install hooks. It is NOT in the KnownDLLs list and
# steam.exe's embedded manifest declares only Microsoft.Windows.Common-Controls,
# so neither KnownDLLs nor SxS redirects the import and the application
# directory wins.
#
# xinput1_4.dll is an opt-in fallback. Steam loads it lazily from a string
# inside SteamUI.dll, so its timing is not guaranteed; it exists for the case
# where the dwmapi entry point does not take effect. Enable with
# -DOMNISTEAM_BUILD_XINPUT_PROXY=ON only when that is actually observed -
# a redundant proxy in the Steam root is an extra DLL Steam may load and an
# extra artifact to keep in sync.
option(OMNISTEAM_BUILD_XINPUT_PROXY "Build the xinput1_4.dll fallback injection proxy" OFF)

if(WIN32)
    add_library(dwmapi SHARED src/Platform/Windows/Proxy/dwmapi.cpp src/Platform/Windows/Proxy/dwmapi.def)
    set_target_properties(dwmapi PROPERTIES
        PREFIX ""
        OUTPUT_NAME "dwmapi"
    )
    target_include_directories(dwmapi PRIVATE src)

    if(OMNISTEAM_BUILD_XINPUT_PROXY)
        # The .def carries the export ordinals (2/3/4/5/7/8/10 + NONAME 100-108)
        # that Big Picture / Guide-button callers import by ordinal; without it
        # an MSVC build exports nothing (no __declspec(dllexport) in the proxy)
        # and a MinGW build loses the ordinal contract. Use it for both
        # toolchains.
        add_library(xinput1_4 SHARED src/Platform/Windows/Proxy/xinput1_4.cpp src/Platform/Windows/Proxy/xinput1_4.def)

        set_target_properties(xinput1_4 PROPERTIES
            PREFIX ""
            OUTPUT_NAME "xinput1_4"
        )
        target_include_directories(xinput1_4 PRIVATE src)
    endif()
endif()
# ---------------------------------------------------------------------------
# OmniSteam Manager Application (Decoupled Dashboard)
# ---------------------------------------------------------------------------
set(MANAGER_SOURCES
    apps/manager/src/main.cpp
    apps/manager/src/SteamApi.cpp
    apps/manager/src/ScriptManager.cpp
    apps/manager/src/StaticAssets.cpp
    apps/manager/src/ApiRouter.cpp
    apps/manager/src/WebServer.cpp
    apps/manager/src/SavePathResolver.cpp
    apps/manager/src/WebDavClient.cpp
    apps/manager/src/CloudSaveManager.cpp
    apps/manager/src/ConfigManager.cpp
    apps/manager/src/DepotKeyStore.cpp
    apps/manager/src/CoreInstaller.cpp
    apps/manager/src/SteamLauncher.cpp
    apps/manager/src/DenuvoImporter.cpp
    apps/manager/src/Doctor.cpp
    apps/manager/src/DaemonService.cpp
    apps/manager/src/Autostart.cpp
)
add_executable(omnisteam_cli ${MANAGER_SOURCES})
add_dependencies(omnisteam_cli omnisteam_build_info)
omni_apply_strict_warnings(omnisteam_cli)
set_target_properties(omnisteam_cli PROPERTIES
    OUTPUT_NAME "omnisteam"
)
target_include_directories(omnisteam_cli PRIVATE apps/manager/src)
target_link_libraries(omnisteam_cli PRIVATE
    OmniPlatform
    tomlplusplus::tomlplusplus
    spdlog::spdlog_header_only
    ${PLATFORM_LIBS}
)
# ---------------------------------------------------------------------------
# Test Suite
# ---------------------------------------------------------------------------
# Test Suite (Domain & Module Organized)
# ---------------------------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()

    # -----------------------------------------------------------------------
    # Shared test support libraries.
    #
    # Before these existed, every test target listed the production sources it
    # needed and compiled them itself: LuaConfig.cpp was built 8 times,
    # Config.cpp 6, and DlcStore / ManifestClient / PatternLoader / SymbolTable
    # / AntiCheatGuard / HookStatus 4 times each. Of 126 compile instances in
    # compile_commands.json only 96 were distinct, because the same source was
    # compiled with different flags per target and ccache could not dedupe them
    # - a real 23% cost, doubled again on the universal macOS build where each
    # TU is compiled for both slices.
    #
    # A STATIC archive is deliberate, not an OBJECT library: an archive only
    # contributes the members a target actually references, so a test that
    # needs one symbol does not drag in the rest. The production core and CLI
    # targets are NOT refactored onto these libraries - their link behaviour
    # (and, on macOS, the __DATA,__interpose section) stays exactly as it was.
    # -----------------------------------------------------------------------

    # Core support: everything under src/ that the tests exercise, EXCEPT
    # main.cpp (its DllMain / __attribute__((constructor)) would run inside a
    # test process) and the hook modules (HookManager.cpp + Hooks_*.cpp, which
    # test_hook_status and test_package_delta deliberately replace with link
    # stubs). None of the files below reference a Hooks_* or HookManager
    # symbol, so the archive cannot pull those members in by accident.
    set(OMNISTEAM_TEST_SUPPORT_SOURCES
        src/Utils/Config/Config.cpp
        src/Utils/Config/LuaConfig.cpp
        src/Utils/Metadata/DlcStore.cpp
        src/Utils/Metadata/ManifestClient.cpp
        src/Utils/Metadata/PatternLoader.cpp
        src/Utils/Metadata/PicsTokenInjector.cpp
        src/Utils/Metadata/StatsClient.cpp
        ${SYMBOLTABLE_SOURCES}
        src/Utils/Tickets/LegacyCDKey.cpp
        src/Utils/Tickets/AppTicket.cpp
        src/Utils/Tickets/EticketClient.cpp
        src/Utils/Security/AntiCheatGuard.cpp
        src/Utils/Process/ProcessInjector.cpp
        src/Hook/HookStatus.cpp
        src/Hook/NetPacketWire.cpp
        src/Hook/NetPacketLogic.cpp
    )
    add_library(omnisteam_test_support STATIC ${OMNISTEAM_TEST_SUPPORT_SOURCES})
    omni_apply_strict_warnings(omnisteam_test_support)
    target_link_libraries(omnisteam_test_support PUBLIC
        OmniPlatform
        tomlplusplus::tomlplusplus
        ${LUA_LIB_TARGET}
        spdlog::spdlog_header_only
        ${PLATFORM_LIBS}
    )

    # Manager support: the apps/manager sources the tests share. main.cpp and
    # DaemonService.cpp stay out - DaemonService owns the daemon entry loop and
    # no test drives it.
    set(OMNISTEAM_MANAGER_TEST_SUPPORT_SOURCES
        apps/manager/src/SteamApi.cpp
        apps/manager/src/ScriptManager.cpp
        apps/manager/src/StaticAssets.cpp
        apps/manager/src/ApiRouter.cpp
        apps/manager/src/WebServer.cpp
        apps/manager/src/SavePathResolver.cpp
        apps/manager/src/WebDavClient.cpp
        apps/manager/src/CloudSaveManager.cpp
        apps/manager/src/ConfigManager.cpp
        apps/manager/src/DepotKeyStore.cpp
        apps/manager/src/CoreInstaller.cpp
        apps/manager/src/SteamLauncher.cpp
        apps/manager/src/DenuvoImporter.cpp
        apps/manager/src/Doctor.cpp
        apps/manager/src/Autostart.cpp
    )
    add_library(omnisteam_manager_test_support STATIC ${OMNISTEAM_MANAGER_TEST_SUPPORT_SOURCES})
    add_dependencies(omnisteam_manager_test_support omnisteam_build_info)
    omni_apply_strict_warnings(omnisteam_manager_test_support)
    target_include_directories(omnisteam_manager_test_support PUBLIC apps/manager/src)
    target_link_libraries(omnisteam_manager_test_support PUBLIC
        OmniPlatform
        tomlplusplus::tomlplusplus
        spdlog::spdlog_header_only
        ${PLATFORM_LIBS}
    )

    # 1. Platform Abstraction Layer (Memory, ByteSearch, Crypto, CredentialStore)
    add_executable(test_platform tests/test_platform.cpp)
    target_link_libraries(test_platform PRIVATE OmniPlatform)
    add_test(NAME PlatformTests COMMAND test_platform)

    # 1b. HTTP Transport Contract (offline: URL allow-list, refusals, timeout budget)
    add_executable(test_http tests/test_http.cpp)
    target_link_libraries(test_http PRIVATE OmniPlatform)
    add_test(NAME HttpTransportTests COMMAND test_http)

    # 2. Steam IPC Protocol & Signature / Manifest Metadata Engine
    add_executable(test_ipc_metadata tests/test_ipc_metadata.cpp)
    target_link_libraries(test_ipc_metadata PRIVATE omnisteam_test_support)
    add_test(NAME IpcMetadataTests COMMAND test_ipc_metadata)
    # 3. Lua Script Manager (Unlock Code Generation, Lifecycle & Hot-Reload)
    add_executable(test_script_manager tests/test_script_manager.cpp)
    target_link_libraries(test_script_manager PRIVATE omnisteam_manager_test_support)
    add_test(NAME ScriptManagerTests COMMAND test_script_manager)

    # 3b. Store + public PICS metadata merge (offline fixtures; pre-order and retired DLC)
    add_executable(test_steam_api tests/test_steam_api.cpp)
    target_link_libraries(test_steam_api PRIVATE omnisteam_manager_test_support)
    add_test(NAME SteamApiMetadataTests COMMAND test_steam_api)

    # 4. Cloud Save & WebDAV Synchronization Engine
    add_executable(test_cloud_save tests/test_cloud_save.cpp)
    target_link_libraries(test_cloud_save PRIVATE omnisteam_manager_test_support)
    add_test(NAME CloudSaveTests COMMAND test_cloud_save)

    # 5. Packaging, Signatures & Decky Plugin Integration
    add_executable(test_packaging_integration tests/test_packaging_integration.cpp)
    target_link_libraries(test_packaging_integration PRIVATE OmniPlatform)
    add_test(NAME PackagingIntegrationTests COMMAND test_packaging_integration)

    # 6. Depot Key Local / Remote Auto-Fetch Store
    add_executable(test_depot_keys tests/test_depot_keys.cpp)
    target_link_libraries(test_depot_keys PRIVATE omnisteam_manager_test_support)
    add_test(NAME DepotKeyTests COMMAND test_depot_keys)

    # 7. PICS Access Token Injector (addtoken -> eMsg 8903)
    add_executable(test_pics_token tests/test_pics_token.cpp)
    target_link_libraries(test_pics_token PRIVATE omnisteam_test_support)
    add_test(NAME PicsTokenTests COMMAND test_pics_token)

    # 8. Stats/achievements protobuf field manipulation
    add_executable(test_callbacks tests/test_callbacks.cpp src/Hook/Hooks_CallBack.cpp)
    target_link_libraries(test_callbacks PRIVATE omnisteam_manager_test_support)
    add_test(NAME CallbackSafetyTests COMMAND test_callbacks)

    add_executable(test_stats_proto tests/test_stats_proto.cpp)
    add_test(NAME StatsProtoTests COMMAND test_stats_proto)

    # 9. Hook registry snapshot & core_status.json serialization (smoke baseline).
    # Compiles HookManager.cpp and HookStatus.cpp itself rather than linking
    # omnisteam_test_support: this suite replaces every Hooks_*::Install /
    # Uninstall with a link stub, so the archive must never contribute a real
    # hook module. HookManager.cpp is deliberately not in that archive for the
    # same reason.
    add_executable(test_hook_status tests/test_hook_status.cpp src/Hook/HookManager.cpp src/Hook/HookStatus.cpp)
    target_link_libraries(test_hook_status PRIVATE OmniPlatform)
    add_test(NAME HookStatusTests COMMAND test_hook_status)

    # 10. Malformed wire-frame bounds (no hook dependencies required)
    add_executable(test_net_packet_wire tests/test_net_packet_wire.cpp)
    target_link_libraries(test_net_packet_wire PRIVATE omnisteam_test_support)
    add_test(NAME NetPacketWireTests COMMAND test_net_packet_wire)

    # 11. Concurrent donor cache writes and persistent record integrity
    add_executable(test_stats_cache tests/test_stats_cache.cpp)
    target_link_libraries(test_stats_cache PRIVATE omnisteam_test_support)
    add_test(NAME StatsCacheTests COMMAND test_stats_cache)

    # 12. Shared JSON field extraction (depth scoping, escapes, malformed input)
    add_executable(test_json_field tests/test_json_field.cpp)
    target_link_libraries(test_json_field PRIVATE OmniPlatform)
    add_test(NAME JsonFieldTests COMMAND test_json_field)

    # 13. API routing gates & offline route table (Host/Origin/token, numeric bounds)
    add_executable(test_api_router tests/test_api_router.cpp)
    target_link_libraries(test_api_router PRIVATE omnisteam_manager_test_support)
    add_test(NAME ApiRouterTests COMMAND test_api_router)

    # 14. WebServer socket contract (concurrency cap, 413, Content-Length completeness)
    add_executable(test_web_server tests/test_web_server.cpp)
    target_link_libraries(test_web_server PRIVATE omnisteam_manager_test_support)
    add_test(NAME WebServerTests COMMAND test_web_server)

    # 15. Package 0 license delta injection ("zero bloat" hot-reload regression).
    # Only Hooks_Package.cpp is compiled here: the suite stubs
    # Hooks_CallBack::PostLicensesUpdated and HookManager::SetHookActive, which
    # the archive does not define, so linking it for everything else is safe.
    add_executable(test_package_delta tests/test_package_delta.cpp src/Hook/Hooks_Package.cpp)
    target_link_libraries(test_package_delta PRIVATE omnisteam_test_support)
    add_test(NAME PackageDeltaTests COMMAND test_package_delta)

    # 16. LuaConfig double-buffered store (parse semantics, snapshot swap, sandbox)
    add_executable(test_lua_config tests/test_lua_config.cpp)
    target_link_libraries(test_lua_config PRIVATE omnisteam_test_support)
    add_test(NAME LuaConfigTests COMMAND test_lua_config)

    # 17. DirectoryWatch backend contract (recursive coverage, late dirs, restart)
    add_executable(test_directory_watch tests/test_directory_watch.cpp)
    target_link_libraries(test_directory_watch PRIVATE OmniPlatform)
    add_test(NAME DirectoryWatchTests COMMAND test_directory_watch)

    # 18. ManifestClient request-code cache (QCRM format, TTL gate, offline fetch)
    add_executable(test_manifest_cache tests/test_manifest_cache.cpp)
    target_link_libraries(test_manifest_cache PRIVATE omnisteam_test_support)
    add_test(NAME ManifestCacheTests COMMAND test_manifest_cache)

    # 19. CM packet business logic (manifest request/header/KV1 parsers, hook-free)
    add_executable(test_net_packet_logic tests/test_net_packet_logic.cpp)
    target_link_libraries(test_net_packet_logic PRIVATE omnisteam_test_support)
    add_test(NAME NetPacketLogicTests COMMAND test_net_packet_logic)

    # 20. HookManager lifecycle with REAL modules (no client: all-inactive,
    # idempotent install/uninstall, Detour transaction round trip). This is the
    # one suite that must link the real hook modules, so it still compiles
    # HookManager.cpp and Hooks_*.cpp directly; everything else comes from the
    # archive. Link order matters: the archive is searched after the explicit
    # objects, so the real HookManager resolves against the real modules.
    add_executable(test_hook_lifecycle tests/test_hook_lifecycle.cpp
        src/Hook/HookManager.cpp
        src/Hook/Hooks_CallBack.cpp src/Hook/Hooks_Decryption.cpp src/Hook/Hooks_IPC.cpp
        src/Hook/Hooks_Manifest.cpp src/Hook/Hooks_Misc.cpp src/Hook/Hooks_NetPacket.cpp
        src/Hook/Hooks_Package.cpp src/Hook/Hooks_SteamUI.cpp)
    target_link_libraries(test_hook_lifecycle PRIVATE omnisteam_test_support)
    add_test(NAME HookLifecycleTests COMMAND test_hook_lifecycle)

    # 21. Autostart login-item registration (file-backed backend; real OS untouched)
    add_executable(test_autostart tests/test_autostart.cpp)
    target_link_libraries(test_autostart PRIVATE omnisteam_manager_test_support)
    add_test(NAME AutostartTests COMMAND test_autostart)
endif()

# ---------------------------------------------------------------------------
# Code Formatting & Static Analysis Targets (Native CMake)
# ---------------------------------------------------------------------------
find_program(CLANG_FORMAT_BIN clang-format)
if(CLANG_FORMAT_BIN)
    file(GLOB_RECURSE ALL_CXX_SOURCE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/apps/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
    )
    add_custom_target(format
        COMMAND ${CLANG_FORMAT_BIN} -i ${ALL_CXX_SOURCE_FILES}
        COMMENT "Running clang-format on all C++ source files..."
    )
    add_custom_target(check-format
        COMMAND ${CLANG_FORMAT_BIN} --dry-run --Werror ${ALL_CXX_SOURCE_FILES}
        COMMENT "Checking code formatting style..."
    )
endif()

find_program(CLANG_TIDY_BIN clang-tidy)
if(CLANG_TIDY_BIN)
    # Analyze only the translation units this platform actually compiles, i.e.
    # the entries in compile_commands.json. A raw glob of src/*.cpp would also
    # feed clang-tidy the OTHER platforms' backends (Platform/Linux, Darwin,
    # Posix, SymbolTable{Linux,Darwin}); on Windows those have no compile entry
    # and their system headers (elf.h, mach-o/dyld.h, curl/curl.h) don't exist,
    # producing spurious clang-diagnostic-errors. Each platform's CI leg lints
    # its own sources; headers still surface via HeaderFilterRegex.
    add_custom_target(lint
        COMMAND ${CMAKE_COMMAND}
            -DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
            -DCLANG_TIDY=${CLANG_TIDY_BIN}
            -DBUILD_DIR=${CMAKE_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/run_clang_tidy.cmake
        COMMENT "Running clang-tidy static analysis (this platform's TUs)..."
    )
endif()
# Packaging is done by .github/workflows/release.yml (per-platform core/cli
# archives with .sha256 sidecars). CPack was configured here but had zero
# install() rules and no workflow consumer - it only produced empty packages.
