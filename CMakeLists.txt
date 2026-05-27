cmake_minimum_required(VERSION 3.28)

project(
    Yucca
    VERSION 0.1.0
    DESCRIPTION "Windows-native Sway/i3-like tiling window manager"
    LANGUAGES CXX
)

# Override CMake's clang/gcc default of `-O3 -DNDEBUG`. Benchmarks
# (tests/benchmarks/interaction_benchmarks.cpp) show `-O2` is faster on the
# interaction hot paths and produces a smaller binary; only the unmodified
# CMake default is rewritten, so explicit `-DCMAKE_CXX_FLAGS_RELEASE=...`
# overrides are preserved.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU"
   AND CMAKE_CXX_FLAGS_RELEASE STREQUAL "-O3 -DNDEBUG")
    set(
        CMAKE_CXX_FLAGS_RELEASE
        "-O2 -DNDEBUG"
        CACHE STRING
        "Flags used by the CXX compiler during RELEASE builds."
        FORCE
    )
endif()

include(CTest)
include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_BINDIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/${CMAKE_INSTALL_LIBDIR}")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(ProjectOptions)
include(YuccaModule)
include(ClangFormat)

yucca_setup_options()
yucca_configure_global_options()

add_subdirectory(modules)
add_subdirectory(apps)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

install(
    EXPORT yuccaTargets
    FILE yuccaTargets.cmake
    NAMESPACE yucca::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/yucca
)
