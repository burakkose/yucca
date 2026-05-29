include_guard(GLOBAL)

option(YUCCA_ENABLE_CLANG_TIDY "Enable clang-tidy during builds" ON)
option(YUCCA_ENABLE_SANITIZERS "Enable the configured sanitizer set" OFF)
option(YUCCA_ENABLE_LTO "Enable link-time optimization for release builds" ON)
set(
    YUCCA_SANITIZERS
    "address;undefined"
    CACHE STRING
    "Semicolon-separated sanitizers to enable when YUCCA_ENABLE_SANITIZERS is ON"
)
set_property(
    CACHE YUCCA_SANITIZERS
    PROPERTY STRINGS
        "address"
        "undefined"
        "address;undefined"
)
option(YUCCA_ENABLE_COVERAGE "Enable LLVM source coverage instrumentation" OFF)
option(YUCCA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(
    YUCCA_ENABLE_FOCUS_TRACE
    "Compile in the focus_trace diagnostic logger (still gated at runtime by the YUCCA_FOCUS_TRACE env var)"
    ON
)

function(yucca_setup_options)
    if(PROJECT_IS_TOP_LEVEL)
        option(BUILD_TESTING "Build tests" ON)
    endif()
endfunction()

function(yucca_configure_global_options)
    if(YUCCA_ENABLE_CLANG_TIDY)
        # Pin to MAJOR >= 22 -- different clang-tidy majors ship different
        # check sets, so a v19-clean tree can flag fresh violations under
        # v22 (and vice versa). CI uses LLVM 22 on both jobs (apt.llvm.org
        # on Linux, LLVM-MinGW UCRT on Windows); local contributors install
        # the same. Bump YUCCA_CLANG_TIDY_REQUIRED_MAJOR (in lockstep with
        # ClangFormat.cmake) to roll the floor forward; that requires
        # auditing any new lints surfaced by the newer version.
        set(YUCCA_CLANG_TIDY_REQUIRED_MAJOR 22)
        find_program(
            yucca_clang_tidy_program
            NAMES clang-tidy-${YUCCA_CLANG_TIDY_REQUIRED_MAJOR} clang-tidy
        )
        if(NOT yucca_clang_tidy_program)
            message(
                FATAL_ERROR
                "YUCCA_ENABLE_CLANG_TIDY is ON but clang-tidy was not found. "
                "Install clang-tidy-${YUCCA_CLANG_TIDY_REQUIRED_MAJOR} or newer "
                "(`pip install clang-tidy==${YUCCA_CLANG_TIDY_REQUIRED_MAJOR}.1.0.1` "
                "works cross-platform)."
            )
        endif()
        execute_process(
            COMMAND "${yucca_clang_tidy_program}" --version
            OUTPUT_VARIABLE _yucca_clang_tidy_version_output
            OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(NOT _yucca_clang_tidy_version_output MATCHES "version ([0-9]+)")
            message(
                FATAL_ERROR
                "Could not parse clang-tidy version from "
                "'${_yucca_clang_tidy_version_output}'"
            )
        endif()
        set(_yucca_clang_tidy_major "${CMAKE_MATCH_1}")
        if(_yucca_clang_tidy_major LESS YUCCA_CLANG_TIDY_REQUIRED_MAJOR)
            message(
                FATAL_ERROR
                "clang-tidy too old: required >= "
                "${YUCCA_CLANG_TIDY_REQUIRED_MAJOR}, found ${_yucca_clang_tidy_major} "
                "at ${yucca_clang_tidy_program}. Different majors ship different "
                "check sets; install clang-tidy-${YUCCA_CLANG_TIDY_REQUIRED_MAJOR} "
                "(`pip install clang-tidy==${YUCCA_CLANG_TIDY_REQUIRED_MAJOR}.1.0.1`) "
                "and pass `-Dyucca_clang_tidy_program=/path/to/it` if it isn't "
                "first on PATH."
            )
        endif()
        set(
            CMAKE_CXX_CLANG_TIDY
            "${yucca_clang_tidy_program};--quiet"
            PARENT_SCOPE
        )
    endif()

    if(YUCCA_ENABLE_COVERAGE)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang")
            add_compile_options(
                $<$<COMPILE_LANGUAGE:CXX>:-fprofile-instr-generate>
                $<$<COMPILE_LANGUAGE:CXX>:-fcoverage-mapping>
            )
            add_link_options(-fprofile-instr-generate -fcoverage-mapping)
        else()
            message(FATAL_ERROR "YUCCA_ENABLE_COVERAGE requires Clang/LLVM")
        endif()
    endif()

    if(YUCCA_ENABLE_SANITIZERS)
        if(NOT YUCCA_SANITIZERS)
            message(FATAL_ERROR "YUCCA_ENABLE_SANITIZERS requires YUCCA_SANITIZERS to name at least one sanitizer")
        endif()
        foreach(yucca_sanitizer IN LISTS YUCCA_SANITIZERS)
            if(
                NOT yucca_sanitizer STREQUAL "address"
                AND NOT yucca_sanitizer STREQUAL "undefined"
                AND NOT yucca_sanitizer STREQUAL "thread"
                AND NOT yucca_sanitizer STREQUAL "leak"
            )
                message(FATAL_ERROR "Unsupported sanitizer: ${yucca_sanitizer}")
            endif()
        endforeach()

        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            include(CheckCXXSourceCompiles)
            list(JOIN YUCCA_SANITIZERS "," yucca_sanitizer_flags)
            # Best-effort, upfront diagnostic for the most common gap:
            # the upstream LLVM compiler-rt runtimes for `address` and
            # `thread` are NOT built for `aarch64-w64-windows-gnu` (the
            # default triple of LLVM-MinGW ARM64). The `check_cxx_source_compiles`
            # probe below would fail anyway, but the resulting "test
            # failed" message is opaque -- this branch turns it into
            # actionable guidance.
            if(
                WIN32
                AND CMAKE_SYSTEM_PROCESSOR MATCHES "(ARM64|arm64|aarch64|AARCH64)"
                AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang"
            )
                foreach(yucca_sanitizer IN LISTS YUCCA_SANITIZERS)
                    if(
                        yucca_sanitizer STREQUAL "address"
                        OR yucca_sanitizer STREQUAL "thread"
                        OR yucca_sanitizer STREQUAL "leak"
                    )
                        message(
                            FATAL_ERROR
                            "Sanitizer '${yucca_sanitizer}' is not available on "
                            "Windows ARM64 with the LLVM-MinGW toolchain: "
                            "upstream LLVM compiler-rt does not ship the "
                            "aarch64-w64-windows-gnu runtime for this sanitizer. "
                            "Use the `windows-ubsan` preset for undefined-behaviour "
                            "checks on this platform, or run the `sanitizers` "
                            "preset under WSL / Linux clang where all sanitizer "
                            "runtimes are available. See docs/development/build.md "
                            "for details."
                        )
                    endif()
                endforeach()
            endif()
            set(CMAKE_REQUIRED_FLAGS "-fsanitize=${yucca_sanitizer_flags}")
            set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=${yucca_sanitizer_flags}")
            unset(YUCCA_SANITIZERS_LINK CACHE)
            check_cxx_source_compiles(
                "int main() { return 0; }"
                YUCCA_SANITIZERS_LINK
            )
            unset(CMAKE_REQUIRED_FLAGS)
            unset(CMAKE_REQUIRED_LINK_OPTIONS)
            if(NOT YUCCA_SANITIZERS_LINK)
                message(FATAL_ERROR "Requested sanitizer set '${yucca_sanitizer_flags}' is not supported by ${CMAKE_CXX_COMPILER}")
            endif()
        else()
            message(FATAL_ERROR "YUCCA_ENABLE_SANITIZERS requires a Clang or GNU toolchain that links the requested sanitizer runtime")
        endif()
    endif()
endfunction()

function(yucca_apply_project_defaults target)
    get_target_property(yucca_target_type ${target} TYPE)

    if(yucca_target_type STREQUAL "INTERFACE_LIBRARY")
        set(yucca_compile_scope INTERFACE)
        set(yucca_feature_scope INTERFACE)
        set(yucca_link_scope INTERFACE)
    elseif(yucca_target_type STREQUAL "EXECUTABLE")
        set(yucca_compile_scope PRIVATE)
        set(yucca_feature_scope PRIVATE)
        set(yucca_link_scope PRIVATE)
    else()
        set(yucca_compile_scope PRIVATE)
        set(yucca_feature_scope PUBLIC)
        set(yucca_link_scope PRIVATE)
    endif()

    target_compile_features(${target} ${yucca_feature_scope} cxx_std_23)

    # Enable link-time optimization for release-style builds. LTO lets the
    # linker inline across translation-unit AND static-library boundaries
    # (the layout-apply hot path crosses 6+ modules), which on this codebase
    # shrinks the daemon binary by ~5-15 % and removes ~10-30 % of the
    # per-call overhead from the engine benchmarks. The cost is configure-
    # time linker setup and slower link steps; the developer `dev` /
    # `windows-clang` debug presets keep LTO off so iterative builds stay
    # snappy. Applied to every non-interface target (executables, static,
    # and shared libraries) so each compilation unit emits LLVM bitcode
    # and the final link gets the full cross-module view.
    if(YUCCA_ENABLE_LTO
       AND CMAKE_BUILD_TYPE MATCHES "Release|RelWithDebInfo|MinSizeRel"
       AND NOT yucca_target_type STREQUAL "INTERFACE_LIBRARY")
        include(CheckIPOSupported)
        check_ipo_supported(RESULT yucca_ipo_supported OUTPUT yucca_ipo_error)
        if(yucca_ipo_supported)
            set_property(
                TARGET ${target}
                PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE
            )
        endif()
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
        target_compile_options(
            ${target}
            ${yucca_compile_scope}
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wsign-conversion
                -Wshadow
                -Wnon-virtual-dtor
                -Wold-style-cast
                -Woverloaded-virtual
                -Wnull-dereference
                -Wdouble-promotion
                -Wformat=2
        )
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang")
        target_compile_options(
            ${target}
            ${yucca_compile_scope}
                -fcolor-diagnostics
                -fno-omit-frame-pointer
        )
    endif()

    # The LLVM-MinGW CRT/libc++/libunwind static archives carry DWARF debug
    # sections that the linker embeds even in Release builds, accounting for
    # ~63 KB of bloat per executable (verified via `llvm-size --format=sysv`).
    # `--strip-debug` removes those DWARF sections at link time but keeps the
    # COFF symbol table, so post-mortem tools (`nm`, `addr2line`) still work.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU"
       AND yucca_target_type STREQUAL "EXECUTABLE")
        target_link_options(
            ${target}
            ${yucca_link_scope}
                $<$<CONFIG:Release>:LINKER:--strip-debug>
        )
    endif()

    if(YUCCA_WARNINGS_AS_ERRORS)
        target_compile_options(${target} ${yucca_compile_scope} -Werror)
    endif()

    if(YUCCA_ENABLE_SANITIZERS)
        list(JOIN YUCCA_SANITIZERS "," yucca_sanitizer_flags)
        target_compile_options(
            ${target}
            ${yucca_compile_scope}
                -fsanitize=${yucca_sanitizer_flags}
                -fno-sanitize-recover=all
        )
        target_link_options(
            ${target}
            ${yucca_link_scope}
                -fsanitize=${yucca_sanitizer_flags}
                -fno-sanitize-recover=all
        )
    endif()
endfunction()

