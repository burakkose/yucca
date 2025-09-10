include_guard(GLOBAL)

find_program(YUCCA_CLANG_FORMAT_PROGRAM NAMES clang-format)

if(NOT YUCCA_CLANG_FORMAT_PROGRAM)
    message(STATUS "clang-format not found; format targets unavailable")
    return()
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
