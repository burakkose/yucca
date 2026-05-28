#pragma once

/// @file
/// Opt-in focus-path diagnostic trace.
///
/// All trace points are no-ops unless the environment variable
/// `YUCCA_FOCUS_TRACE` is set when the daemon starts. When set, every
/// `focus_trace()` call appends one timestamped line to the file path
/// given by the env var (or to `%TEMP%\\yucca-focus.log` if the value
/// is `"1"` or empty). The file is opened on the first call, locked
/// per write, and line-buffered so traces survive a daemon crash.
///
/// This is a deliberately heavy hammer: tracing is exhaustive and
/// allocates per call. It exists solely to debug focus-loop and
/// foreground-storm regressions. Do not leave it on in production.

#include <string_view>

namespace yucca::platform
{

/// Append a tagged trace line. The two strings are joined by ": ".
/// Both arguments are copied into a `std::string` for formatting,
/// so callers may pass temporaries.
void focus_trace(std::string_view tag, std::string_view detail) noexcept;

/// Convenience overload for a single message.
inline void focus_trace(std::string_view tag) noexcept
{
    focus_trace(tag, {});
}

} // namespace yucca::platform
