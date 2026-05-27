include_guard(GLOBAL)

# `.clang-format` uses keys introduced in clang-format 19 (e.g.
# `BreakAfterReturnType: ExceptShortType`), so prefer the explicit
# versioned binary names first. Falls back to plain `clang-format` for
# environments that already ship a recent enough one (e.g. the
# LLVM-MinGW toolchain on Windows). The version-floor check below
# turns "unknown key" runtime failures into a clear configure-time
# error pointing at the version requirement.
find_program(YUCCA_CLANG_FORMAT_PROGRAM NAMES clang-format-20 clang-format-19 clang-format)

if(NOT YUCCA_CLANG_FORMAT_PROGRAM)
    message(STATUS "clang-format not found; format targets unavailable")
    return()
endif()

execute_process(
    COMMAND "${YUCCA_CLANG_FORMAT_PROGRAM}" --version
    OUTPUT_VARIABLE _yucca_clang_format_version_output
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(_yucca_clang_format_version_output MATCHES "version ([0-9]+)")
    set(_yucca_clang_format_major "${CMAKE_MATCH_1}")
    if(_yucca_clang_format_major LESS 19)
        message(
            WARNING
            "clang-format >= 19 required (found ${YUCCA_CLANG_FORMAT_PROGRAM} "
            "version ${_yucca_clang_format_major}); .clang-format uses keys "
            "introduced in clang-format 19. Format targets disabled — install "
            "clang-format-19 (e.g. `apt-get install clang-format-19`) or newer."
        )
        return()
    endif()
endif()

file(
    GLOB_RECURSE YUCCA_FORMAT_SOURCES
    CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/apps/*.cpp"
    "${CMAKE_SOURCE_DIR}/apps/*.hpp"
    "${CMAKE_SOURCE_DIR}/modules/*.cpp"
    "${CMAKE_SOURCE_DIR}/modules/*.hpp"
    "${CMAKE_SOURCE_DIR}/modules/*.inl"
    "${CMAKE_SOURCE_DIR}/tests/*.cpp"
    "${CMAKE_SOURCE_DIR}/tests/*.hpp"
)

add_custom_target(
    format-check
    COMMAND "${YUCCA_CLANG_FORMAT_PROGRAM}" --dry-run --Werror ${YUCCA_FORMAT_SOURCES}
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Checking clang-format compliance"
    VERBATIM
)

add_custom_target(
    format-fix
    COMMAND "${YUCCA_CLANG_FORMAT_PROGRAM}" -i ${YUCCA_FORMAT_SOURCES}
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Formatting source files"
    VERBATIM
)
