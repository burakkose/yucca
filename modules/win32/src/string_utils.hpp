#pragma once

/// @file
/// String and error-formatting helpers used throughout the Win32 backend.
/// These are free functions in `yucca::win32::detail` because they have no
/// state and need to be linked from every translation unit in the win32
/// module.

#include <string>
#include <string_view>

#include <windows.h>

namespace yucca::win32::detail
{

/// Converts a UTF-16 wide-string view to UTF-8. Returns an empty string for
/// empty input or when the conversion size query / write itself fails; the
/// backend treats string conversion failure as recoverable everywhere.
[[nodiscard]] std::string wide_to_utf8(std::wstring_view text);

/// Converts a UTF-8 view to UTF-16. The conversion uses
/// `MB_ERR_INVALID_CHARS` so malformed UTF-8 returns an empty string rather
/// than producing a U+FFFD replacement char which would silently corrupt
/// downstream Win32 calls.
[[nodiscard]] std::wstring utf8_to_wide(std::string_view text);

/// Formats `prefix` with `GetLastError()` and its `FormatMessageW`
/// description so backend error logs identify which Win32 call failed and
/// why. Safe to call when `GetLastError()` returns `ERROR_SUCCESS` -- the
/// prefix is returned unchanged.
[[nodiscard]] std::string last_error_message(std::string_view prefix);

/// ASCII-only lowercase, used by hotkey parsing so binding parsing does
/// not depend on the user's current code page. Non-ASCII characters are
/// passed through unchanged.
[[nodiscard]] std::wstring lower_ascii(std::wstring_view text);

} // namespace yucca::win32::detail
