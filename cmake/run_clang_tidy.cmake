# Runs clang-tidy over exactly the translation units this platform compiles,
# as listed in compile_commands.json. Filtering to first-party sources under
# src/, apps/ and tests/ keeps vendored deps (funchook/capstone/lua/spdlog in
# .cache or build/_deps) and the OTHER platforms' backends out of the analysis:
# a foreign backend has no compile entry here and its system headers do not
# exist on this host, which would otherwise raise clang-diagnostic-errors.
#
# Invoked by the `lint` custom target with:
#   -DCOMPILE_COMMANDS=<build>/compile_commands.json
#   -DCLANG_TIDY=<path to clang-tidy>
#   -DBUILD_DIR=<build>

if(NOT EXISTS "${COMPILE_COMMANDS}")
    message(FATAL_ERROR "compile_commands.json not found at ${COMPILE_COMMANDS}; configure with CMAKE_EXPORT_COMPILE_COMMANDS=ON first")
endif()

file(READ "${COMPILE_COMMANDS}" _db)
# Extract every "file": "<path>" value. CMake regex is greedy per-match, so
# match the quoted path explicitly (no embedded quotes in our paths).
string(REGEX MATCHALL "\"file\"[ \t\r\n]*:[ \t\r\n]*\"[^\"]+\"" _entries "${_db}")

set(_sources "")
foreach(_entry IN LISTS _entries)
    string(REGEX REPLACE "^\"file\"[ \t\r\n]*:[ \t\r\n]*\"([^\"]+)\"$" "\\1" _file "${_entry}")
    # Normalize backslashes so the substring tests are platform-agnostic.
    string(REPLACE "\\" "/" _file "${_file}")
    # First-party C++ translation units only.
    if(_file MATCHES "/(src|apps|tests)/.*\\.cpp$")
        # Skip vendored / generated trees that may live under those names.
        if(NOT _file MATCHES "/(\\.cache|_deps|node_modules)/")
            list(APPEND _sources "${_file}")
        endif()
    endif()
endforeach()

list(REMOVE_DUPLICATES _sources)
list(LENGTH _sources _count)
if(_count EQUAL 0)
    message(FATAL_ERROR "No first-party translation units found in ${COMPILE_COMMANDS}")
endif()
message(STATUS "clang-tidy: analyzing ${_count} translation unit(s)")

execute_process(
    COMMAND "${CLANG_TIDY}" -p "${BUILD_DIR}" --quiet ${_sources}
    RESULT_VARIABLE _rc
)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "clang-tidy reported issues (exit ${_rc})")
endif()