# Runs on every build via the omnisteam_build_info target. Rewrites the generated
# header only when content changes (copy_if_different) so unchanged HEAD builds
# never trigger needless recompilation, while commits after configure are picked up.
if(GIT_EXECUTABLE)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE GIT_COMMIT_HASH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE GIT_RESULT
    )
    if(NOT GIT_RESULT EQUAL 0 OR NOT GIT_COMMIT_HASH)
        set(GIT_COMMIT_HASH "unknown")
    endif()
else()
    set(GIT_COMMIT_HASH "unknown")
endif()

# Keep the original build timestamp when the commit line already matches, so a
# no-op rebuild produces byte-identical content and leaves the header mtime alone.
set(BUILD_TIMESTAMP "")
if(EXISTS "${OUTPUT}")
    file(STRINGS "${OUTPUT}" COMMIT_LINE REGEX "^#define OMNISTEAM_GIT_COMMIT ")
    file(STRINGS "${OUTPUT}" TIMESTAMP_LINE REGEX "^#define OMNISTEAM_BUILD_TIMESTAMP ")
    if(COMMIT_LINE STREQUAL "#define OMNISTEAM_GIT_COMMIT \"${GIT_COMMIT_HASH}\"" AND TIMESTAMP_LINE)
        string(REGEX REPLACE "^#define OMNISTEAM_BUILD_TIMESTAMP \"([^\"]*)\".*$" "\\1" BUILD_TIMESTAMP "${TIMESTAMP_LINE}")
    endif()
endif()
if(NOT BUILD_TIMESTAMP)
    string(TIMESTAMP BUILD_TIMESTAMP "%Y-%m-%d %H:%M:%S UTC" UTC)
endif()

set(GENERATED_TMP "${OUTPUT}.tmp")
configure_file("${TEMPLATE}" "${GENERATED_TMP}" @ONLY)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${GENERATED_TMP}" "${OUTPUT}"
    RESULT_VARIABLE COPY_RESULT
)
file(REMOVE "${GENERATED_TMP}")
if(NOT COPY_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to update ${OUTPUT} (exit ${COPY_RESULT})")
endif()
