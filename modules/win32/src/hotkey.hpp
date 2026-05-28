#pragma once

/// @file
/// Hotkey-binding parser. The actual `(modifiers, vkey) -> binding`
/// table lives in `KeyboardHookTable` (see `keyboard_hook.hpp`) so the
/// `WH_KEYBOARD_LL` hook proc can look chords up directly without
/// going through `RegisterHotKey`.
///
/// History: until the low-level keyboard hook landed, this header
/// owned a `RegisterHotKey`-backed registry. That mechanism cannot
/// observe Alt-based chords while the focused window is in menu mode
/// (a documented limitation -- see `RegisterHotKey` MSDN: *"If a
/// window is in menu mode, hotkeys that involve the ALT key are not
/// handled."*). Apps like Notepad enter menu mode the instant Alt is
/// tapped, so users on the WM saw `Alt+Arrow` "freeze" after rapid
/// Alt mashing. The hook proc bypasses menu mode entirely.

#include <optional>
#include <string_view>

#include <windows.h>

namespace yucca::win32::detail
{

/// Parsed Win32 hotkey: modifier mask + virtual-key code. Exposed for
/// callers that need to inspect what an i3/Sway-syntax binding string
/// resolved to.
struct ParsedHotkey final
{
    UINT modifiers{};
    UINT virtual_key{};
};

/// Parses an i3/Sway-style binding string such as `"Mod1+Shift+2"` into
/// a `ParsedHotkey`. Returns `std::nullopt` on any parse failure -- the
/// daemon then surfaces a registration diagnostic for the binding.
[[nodiscard]] std::optional<ParsedHotkey> parse_hotkey(std::string_view key);

} // namespace yucca::win32::detail
