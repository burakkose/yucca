#pragma once

/// @file
/// Owns the daemon's global hotkey table. Bridges `RegisterHotKey`'s
/// HWND-bound, integer-keyed registration to Yucca's string-keyed
/// bindings: the binding string is parsed once (via `parse_hotkey` in the
/// .cpp), registered with a monotonically-assigned int id, and the
/// reverse lookup `id → key` is provided so `WM_HOTKEY` callbacks can
/// translate the wparam back into the original binding string.
///
/// Thread affinity: every public method must run on the message-window
/// thread that bound the registry. `RegisterHotKey`/`UnregisterHotKey`
/// route through that window's message queue, so cross-thread access
/// would silently miss `WM_HOTKEY` deliveries.

#include "yucca/platform/backend.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "thread_affinity.hpp"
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

class HotkeyRegistry final
{
public:
    HotkeyRegistry() = default;
    HotkeyRegistry(const HotkeyRegistry&) = delete;
    HotkeyRegistry(HotkeyRegistry&&) = delete;
    HotkeyRegistry& operator=(const HotkeyRegistry&) = delete;
    HotkeyRegistry& operator=(HotkeyRegistry&&) = delete;

    ~HotkeyRegistry()
    {
        reset();
    }

    /// Binds the registry to a message-pump window. All subsequent
    /// `RegisterHotKey` calls deliver `WM_HOTKEY` to this window.
    void bind_to(HWND window) noexcept;

    /// Registers `key` with the OS under `id`, using pre-parsed
    /// modifiers+VK. Returns a `HotkeyRegistrationResult` whose
    /// `registered` flag carries success/failure; the daemon emits one
    /// per binding so user-facing diagnostics are per-key.
    [[nodiscard]] platform::HotkeyRegistrationResult register_hotkey(
        int id,
        std::string_view key,
        UINT modifiers,
        UINT virtual_key
    );

    /// Looks up the original binding string for a `WM_HOTKEY` wparam id.
    [[nodiscard]] std::optional<std::string> key_for(int id) const;

    /// Unregisters every hotkey and clears the table. Safe to call from
    /// the destructor and from a config reload.
    void reset() noexcept;

private:
    ThreadAffinity m_affinity;
    HWND m_window{};
    mutable std::mutex m_mutex;
    std::unordered_map<int, std::string> m_hotkeys;
};

} // namespace yucca::win32::detail
