include_guard(GLOBAL)

# The repo is formatted with clang-format >= 22 (see `.clang-format`).
# Different majors disagree on trailing commas, brace wrapping, and
# similar nuances, so accepting "anything available" would let CI and
# local contributors diverge. Pinning a single floor major guarantees
# bit-identical output across Linux CI, Windows CI, and every
# contributor machine that runs `cmake --build --target format-fix`
# before pushing.
#
# To roll the floor forward: bump the major below, run
# `clang-format-<new> -i` over `${YUCCA_FORMAT_SOURCES}`, commit the
# reformat as one style-only commit, and update CI / `build.ps1`
# install steps to match.
set(YUCCA_CLANG_FORMAT_REQUIRED_MAJOR 22)

# Prefer the explicit versioned binary name first so machines that
# carry multiple clang-formats (e.g. distro v19 alongside an
# apt.llvm.org or pip-installed newer one) pick the matching one
# without needing PATH gymnastics.
find_program(
    YUCCA_CLANG_FORMAT_PROGRAM
    NAMES clang-format-${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR} clang-format
)

if(NOT YUCCA_CLANG_FORMAT_PROGRAM)
    message(
        WARNING
        "clang-format not found; format targets disabled. Install "
        "clang-format-${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR} or newer "
        "(`pip install clang-format==${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR}.1.5` "
        "works cross-platform; on Debian/Ubuntu use the apt.llvm.org repo)."
    )
    return()
endif()

execute_process(
    COMMAND "${YUCCA_CLANG_FORMAT_PROGRAM}" --version
    OUTPUT_VARIABLE _yucca_clang_format_version_output
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT _yucca_clang_format_version_output MATCHES "version ([0-9]+)")
    message(
        FATAL_ERROR
        "Could not parse clang-format version from "
        "'${_yucca_clang_format_version_output}'"
    )
endif()
set(_yucca_clang_format_major "${CMAKE_MATCH_1}")
if(_yucca_clang_format_major LESS YUCCA_CLANG_FORMAT_REQUIRED_MAJOR)
    message(
        FATAL_ERROR
        "clang-format too old: required >= "
        "${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR}, found ${_yucca_clang_format_major} "
        "at ${YUCCA_CLANG_FORMAT_PROGRAM}. The repo is formatted to this "
        "major; using an older one would silently produce a different style. "
        "Install clang-format-${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR} "
        "(`pip install clang-format==${YUCCA_CLANG_FORMAT_REQUIRED_MAJOR}.1.5`) "
        "and pass `-DYUCCA_CLANG_FORMAT_PROGRAM=/path/to/it` if it isn't first "
        "on PATH."
    )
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
