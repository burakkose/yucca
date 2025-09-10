# Clang / LLVM-MinGW toolchain for native Windows builds.
#
# Targets the host machine's CPU automatically: clang's default triple is
# the build host's (`aarch64-w64-windows-gnu` on Windows ARM64,
# `x86_64-w64-windows-gnu` on Windows x86_64), so no explicit
# `-target` flag is needed. CMake learns the architecture from the
# compiler at configure time and propagates it to
# `CMAKE_SYSTEM_PROCESSOR` so dependent code can branch on it without
# manual host-detection in `CMakeLists.txt`.
#
# The toolchain assumes an LLVM-MinGW UCRT installation (the
# `MartinStorsjo.LLVM-MinGW.UCRT` WinGet package on Windows; the
# Arch-style `mingw-w64-clang-{x86_64,aarch64}-toolchain` on Linux
# cross compiles), which ships `clang`, `clang++`, `clang-tidy`,
# `clang-format`, `lld`, `llvm-windres`, and the rest of the
# binutils-equivalent set in one folder. We pin the linker to
# `lld-link` style behaviour via `-fuse-ld=lld` so we don't pick up
# any binutils `ld` that might be present in PATH.

set(CMAKE_SYSTEM_NAME Windows)

# Auto-detect target architecture from the build host. Native builds
# (the default use case for this toolchain) want the host's arch;
# explicit cross-compiles can override `CMAKE_SYSTEM_PROCESSOR` on the
# command line. Without this, `CMAKE_SYSTEM_PROCESSOR` is empty when a
# toolchain file is used, which breaks downstream `if(... MATCHES ...)`
# checks that branch on architecture (e.g. the sanitizer-runtime
# availability probe in `cmake/ProjectOptions.cmake`).
if(NOT DEFINED CMAKE_SYSTEM_PROCESSOR)
    if(DEFINED ENV{PROCESSOR_ARCHITECTURE})
        set(CMAKE_SYSTEM_PROCESSOR "$ENV{PROCESSOR_ARCHITECTURE}")
    elseif(CMAKE_HOST_SYSTEM_PROCESSOR)
        set(CMAKE_SYSTEM_PROCESSOR "${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()
endif()

set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_RC_COMPILER llvm-windres)
set(CMAKE_AR llvm-ar)
set(CMAKE_RANLIB llvm-ranlib)

set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-fuse-ld=lld")
