#pragma once

/// @file
/// Two-stage zero-cost diagnostic logger for focus, foreground, and
/// fullscreen debugging.
///
/// API:
///
///     yucca::logging::init();                          // call once from main
///     yucca::logging::log("tag");                      // tag only
///     yucca::logging::log("tag", "literal text");      // tag + literal
///     yucca::logging::log("tag", "id={}", x);          // tag + std::format
///
/// The format string is validated at compile time via `std::format_string`,
/// so a bad `{}` placeholder is a compile error even when logging is
/// disabled. This catches stale format strings that would otherwise lurk
/// in shipped binaries.
///
/// Cost model:
///
/// * **Compile-time gate.** Defining `YUCCA_LOGGING=0` (CMake option
///   `YUCCA_ENABLE_LOGGING=OFF`) turns every `log()` into an empty
///   `constexpr` function the optimiser deletes. Nothing links in:
///   no sink, no formatter, no log strings.
/// * **Runtime gate.** When compile-enabled, each `log()` is a single
///   relaxed atomic load plus an `[[unlikely]]` branch. The std::format
///   work only runs when `init()` successfully opened the sink at
///   startup.
///
/// Arguments are evaluated at the call site BEFORE the gate check, so
/// callers should keep them cheap (literals, scalars, references to
/// existing objects). Anything that would allocate or call a non-trivial
/// function belongs inside its own diagnostic helper guarded by
/// `if (yucca::logging::enabled())`.

#ifndef YUCCA_LOGGING
    #define YUCCA_LOGGING 1
#endif

#include <string_view>

#if YUCCA_LOGGING
    #include <array>
    #include <atomic>
    #include <cstddef>
    #include <format>
    #include <iterator>
    #include <utility>
#endif

namespace yucca::logging
{

/// Read `YUCCA_LOG` from the environment and, if set, open the log
/// sink. The first call wins; subsequent calls are no-ops. Must be
/// called before any thread can emit log lines. When the compile-time
/// gate is off this is an empty stub.
void init() noexcept;

#if YUCCA_LOGGING

namespace detail
{

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
extern std::atomic<bool> runtime_enabled;

/// Internal sink writer. Do not call from outside `log()`: it
/// assumes the runtime gate has already been checked.
void emit(std::string_view tag, std::string_view detail) noexcept;

} // namespace detail

[[nodiscard]] inline bool enabled() noexcept
{
    return detail::runtime_enabled.load(std::memory_order_relaxed);
}

inline void log(std::string_view tag) noexcept
{
    if(enabled()) [[unlikely]]
    {
        detail::emit(tag, std::string_view{});
    }
}

template<class... Args>
inline void log(std::string_view tag, std::format_string<Args...> fmt, Args&&... args) noexcept
{
    if(enabled()) [[unlikely]]
    {
        constexpr std::size_t buffer_size = 512;
        try
        {
            std::array<char, buffer_size> buffer{};
            const auto result =
                std::format_to_n(buffer.data(), buffer_size - 1, fmt, std::forward<Args>(args)...);
            const auto length = static_cast<std::size_t>(
                std::distance(buffer.data(), static_cast<char*>(result.out))
            );
            detail::emit(tag, std::string_view{buffer.data(), length});
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Formatting failures (bad custom formatter, allocation
            // failure) are silently dropped: logging must never
            // escape to the caller, and we cannot log the failure
            // because that would recurse.
        }
    }
}

#else // YUCCA_LOGGING == 0

[[nodiscard]] constexpr bool enabled() noexcept
{
    return false;
}

constexpr void log(std::string_view /*tag*/) noexcept {}

template<class... Args>
constexpr void log(
    std::string_view /*tag*/,
    std::format_string<Args...> /*fmt*/,
    Args&&... /*args*/
) noexcept
{
    // Format string is still consteval-validated above; body discards.
}

#endif

} // namespace yucca::logging
