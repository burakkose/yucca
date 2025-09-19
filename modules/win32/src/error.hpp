#pragma once

/// @file
/// Trivial helper for constructing `platform::BackendError`. Lives in its
/// own header because both `win32_native_window` and `win32_backend.cpp`
/// (and future extracted components) need it; keeping it inline avoids a
/// dedicated .cpp for a one-liner.

#include "yucca/core/error.hpp"
#include "yucca/platform/backend.hpp"

#include <string>
#include <utility>

namespace yucca::win32::detail
{

[[nodiscard]] inline platform::BackendError make_error(core::ErrorCode code, std::string message)
{
    return platform::BackendError{.code = code, .message = std::move(message)};
}

} // namespace yucca::win32::detail
