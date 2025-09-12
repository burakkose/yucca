#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace yucca::core
{

/// Error categories emitted by platform-neutral core code.
enum class ErrorCode : std::uint8_t
{
    empty_input,
    unsupported_command,
    invalid_argument,
    config_parse_error,
    no_focused_window,
    duplicate_window,
    unknown_window,
};

/// Recoverable core error with a human-readable diagnostic.
struct Error final
{
    ErrorCode code{ErrorCode::invalid_argument};
    std::string message;
};

/// Config parsing error annotated with the source line that failed.
struct ConfigParseError final
{
    std::size_t line{};
    Error error;
};

} // namespace yucca::core
