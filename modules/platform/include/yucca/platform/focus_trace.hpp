#pragma once

/// @file
/// Two-stage zero-cost diagnostic trace for focus, foreground, and
/// fullscreen debugging.
///
/// Call sites use the `YUCCA_TRACE` / `YUCCA_TRACEF` macros. Cost is
/// controlled by two independent layers:
///
/// * **Compile-time gate.** When the preprocessor symbol
///   `YUCCA_FOCUS_TRACE` is defined to `0` (CMake option
///   `YUCCA_ENABLE_FOCUS_TRACE=OFF`), both macros expand to a
///   discarded `void` expression. Format arguments are never
///   evaluated; nothing is linked in. True zero cost.
/// * **Runtime gate.** When compile-time-enabled, each macro performs
///   a single relaxed atomic load and branches on the result with
///   `[[unlikely]]`. The runtime switch is set by
///   `focus_trace_init()` from the `YUCCA_FOCUS_TRACE` environment
///   variable. If the env var is unset, the cost per site is one
///   relaxed load and one mispredicted-once branch: no formatting,
///   no allocation, no virtual dispatch.
///
/// `YUCCA_TRACEF` uses `std::format` with a `std::format_string` for
/// compile-time placeholder checking, and formats into a 512-byte
/// stack buffer to avoid heap allocation on the slow path as well.

#ifndef YUCCA_FOCUS_TRACE
    #define YUCCA_FOCUS_TRACE 1
#endif

#include <string_view>

#if YUCCA_FOCUS_TRACE
    #include <array>
    #include <atomic>
    #include <cstddef>
    #include <format>
    #include <iterator>
    #include <utility>
#endif

namespace yucca::platform
{

/// Read `YUCCA_FOCUS_TRACE` from the environment and, if set, open
/// the trace sink. The first call wins; subsequent calls are no-ops.
/// Must be called before any thread can emit traces. When the
/// compile-time gate is off this function is an empty stub.
void focus_trace_init() noexcept;

#if YUCCA_FOCUS_TRACE

namespace detail
{

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
extern std::atomic<bool> focus_trace_runtime_enabled;

/// Internal sink writer. Do not call from outside the macros: it
/// assumes the runtime gate has already been checked.
void focus_trace_emit(std::string_view tag, std::string_view detail) noexcept;

template<class... Args>
void focus_trace_emit_fmt(
    std::string_view tag,
    std::format_string<Args...> fmt,
    Args&&... args
) noexcept
{
    constexpr std::size_t buffer_size = 512;
    try
    {
        std::array<char, buffer_size> buffer{};
        const auto result =
            std::format_to_n(buffer.data(), buffer_size - 1, fmt, std::forward<Args>(args)...);
        const auto length =
            static_cast<std::size_t>(std::distance(buffer.data(), static_cast<char*>(result.out)));
        focus_trace_emit(tag, std::string_view{buffer.data(), length});
    }
    catch(...) // NOLINT(bugprone-empty-catch)
    {
        // Trace must never escape; format failures are silently dropped.
    }
}

} // namespace detail

[[nodiscard]] inline bool focus_trace_enabled() noexcept
{
    return detail::focus_trace_runtime_enabled.load(std::memory_order_relaxed);
}

    // NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
    #define YUCCA_TRACE(tag)                                                                       \
        do                                                                                         \
        {                                                                                          \
            if(::yucca::platform::focus_trace_enabled()) [[unlikely]]                              \
            {                                                                                      \
                ::yucca::platform::detail::focus_trace_emit((tag), ::std::string_view{});          \
            }                                                                                      \
        } while(false)

    // NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
    #define YUCCA_TRACEF(tag, fmt, ...)                                                            \
        do                                                                                         \
        {                                                                                          \
            if(::yucca::platform::focus_trace_enabled()) [[unlikely]]                              \
            {                                                                                      \
                ::yucca::platform::detail::focus_trace_emit_fmt(                                   \
                    (tag),                                                                         \
                    (fmt)__VA_OPT__(, ) __VA_ARGS__                                                \
                );                                                                                 \
            }                                                                                      \
        } while(false)

#else // YUCCA_FOCUS_TRACE == 0

[[nodiscard]] constexpr bool focus_trace_enabled() noexcept
{
    return false;
}

    #define YUCCA_TRACE(tag) (static_cast<void>(0))
    #define YUCCA_TRACEF(tag, fmt, ...) (static_cast<void>(0))

#endif

} // namespace yucca::platform
