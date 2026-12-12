#pragma once

/// @file
/// Low-level keyboard hook (`WH_KEYBOARD_LL`) used to deliver hotkey
/// events without going through `RegisterHotKey`.
///
/// `RegisterHotKey` cannot observe Alt-based chords while a focused
/// window is in menu mode (Microsoft documents this explicitly under
/// `RegisterHotKey`: *"If a window is in menu mode, hotkeys that
/// involve the ALT key are not handled."*). Apps like Notepad, classic
/// Office, and many Win32 dialogs enter menu mode the instant the user
/// taps Alt -- so a rapid `Alt` mash followed by `Alt+Left` shows up
/// in user-land as "the WM froze and dropped my Alt+Arrow keys" even
/// though yucca's pump is healthy. Switching to `WH_KEYBOARD_LL`
/// (the same approach GlazeWM, komorebi, and AutoHotkey use) sidesteps
/// menu mode entirely: every keystroke is funneled through the hook
/// before any window-level routing happens.
///
/// Thread affinity: the hook MUST be installed by the same thread that
/// pumps messages for `message_window`. Windows delivers
/// `WH_KEYBOARD_LL` callbacks inline on the installing thread's
/// message-pump dispatch (`GetMessage` / `PeekMessage` /
/// `MsgWaitForMultipleObjects`), so a hook installed from a worker
/// thread would simply never fire. Yucca always installs from the
/// pump thread.
///
/// Performance: the hook proc runs synchronously for every key the
/// user types in any process. Windows enforces a per-hook timeout
/// (default 300 ms via `LowLevelHooksTimeout`) and will silently
/// disable hooks that exceed it. The lookup path here is a hashed
/// `(modifiers, vkey) -> binding` query under a short-lived mutex --
/// well under a microsecond on modern hardware.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "thread_affinity.hpp"
#include <windows.h>

namespace yucca::win32::detail
{

/// Outcome of a chord lookup. The binding string is the original
/// i3/Sway-syntax key the user wrote in `~/.config/yucca/config`, so
/// the controller can dispatch by name without re-parsing.
struct ChordMatch final
{
    std::string binding;
    bool allow_repeat{};
};

/// Thread-safe `(modifiers, virtual_key) -> binding` table used by the
/// low-level hook proc to translate raw key events into hotkey
/// dispatches. The table is rebuilt on every config reload via
/// `register_chord` / `reset`; lookups happen from the hook proc on
/// every keystroke.
class KeyboardHookTable final
{
public:
    KeyboardHookTable() = default;
    KeyboardHookTable(const KeyboardHookTable&) = delete;
    KeyboardHookTable(KeyboardHookTable&&) = delete;
    KeyboardHookTable& operator=(const KeyboardHookTable&) = delete;
    KeyboardHookTable& operator=(KeyboardHookTable&&) = delete;
    ~KeyboardHookTable() = default;

    /// Registers a chord. Returns `false` if the same `(modifiers,
    /// virtual_key)` pair is already bound -- the caller surfaces that
    /// as a registration diagnostic to the user.
    [[nodiscard]] bool register_chord(
        std::string binding,
        UINT modifiers,
        UINT virtual_key,
        bool allow_repeat
    );

    /// Looks up the binding string for the given key state. Called on
    /// every keystroke from the hook proc, so the implementation is
    /// kept on the fast path: one hashed lookup plus a tiny copy. The
    /// returned `ChordMatch` is by-value so the caller does not need
    /// to hold the mutex across the dispatch.
    [[nodiscard]] std::optional<ChordMatch> find_chord(UINT modifiers, UINT virtual_key) const;

    /// Drops every registered chord. Safe to call from the pump thread
    /// before re-registering on config reload.
    void reset();

private:
    struct ChordKey final
    {
        UINT modifiers{};
        UINT virtual_key{};

        bool operator==(const ChordKey&) const = default;
    };

    struct ChordKeyHasher final
    {
        std::size_t operator()(const ChordKey& key) const noexcept
        {
            return (static_cast<std::size_t>(key.modifiers) << 16U)
                 ^ static_cast<std::size_t>(key.virtual_key);
        }
    };

    mutable std::mutex m_mutex;
    std::unordered_map<ChordKey, ChordMatch, ChordKeyHasher> m_chords;
};

/// Sink the hook proc calls when a chord matches. Implementations
/// enqueue a `HotkeyPressedEvent` and may also wake the pump. The
/// dispatcher runs on the pump thread (the hook callback fires inline
/// on the installing thread), so the implementation does not need its
/// own locking.
using HookEventSink = std::function<void(const ChordMatch& match)>;

/// Optional predicate queried inside the hook proc only after a bound
/// chord matches. When it returns `true`, the hook proc passes the
/// keystroke through untouched to the foreground application instead of
/// swallowing it as a host hotkey (used for native/browser fullscreen
/// remote-desktop sessions). Must be fast, lock-free, and non-throwing.
using HookPassthroughPredicate = std::function<bool()>;

/// RAII wrapper around `SetWindowsHookEx(WH_KEYBOARD_LL, ...)`. Only
/// one instance may be active per process; the hook proc looks the
/// active instance up via a static atomic so the C-ABI callback can
/// recover its context without per-call indirection.
class LowLevelKeyboardHook final
{
public:
    LowLevelKeyboardHook(const LowLevelKeyboardHook&) = delete;
    LowLevelKeyboardHook(LowLevelKeyboardHook&&) = delete;
    LowLevelKeyboardHook& operator=(const LowLevelKeyboardHook&) = delete;
    LowLevelKeyboardHook& operator=(LowLevelKeyboardHook&&) = delete;

    /// Installs the hook on the calling thread. Throws
    /// `std::runtime_error` if `SetWindowsHookEx` fails or another
    /// instance is already active. `table` and `sink` are borrowed and
    /// must outlive the hook.
    LowLevelKeyboardHook(
        KeyboardHookTable& table,
        HookEventSink sink,
        HookPassthroughPredicate should_passthrough = {}
    );

    ~LowLevelKeyboardHook();

private:
    static LRESULT CALLBACK hook_proc(int code, WPARAM w_param, LPARAM l_param) noexcept;

    /// Single-active-instance handoff so the static `hook_proc` can
    /// recover its context. The pointer is set in the constructor and
    /// cleared in the destructor; concurrent install/uninstall is
    /// blocked by the throw on the second install.
    [[nodiscard]] static std::atomic<LowLevelKeyboardHook*>& active_instance() noexcept;

    [[nodiscard]] bool is_chord_auto_repeat(UINT virtual_key) noexcept;
    void note_chord_key_up(UINT virtual_key) noexcept;

    ThreadAffinity m_affinity;
    HHOOK m_hook{};
    KeyboardHookTable& m_table;
    HookEventSink m_sink;
    HookPassthroughPredicate m_should_passthrough;
    /// Tracks which virtual keys are currently considered "still
    /// pressed" by us so a subsequent key-down on the same VK is
    /// treated as auto-repeat. WH_KEYBOARD_LL does not flag autorepeat
    /// (KBDLLHOOKSTRUCT has no `wRepeatCount`), so we track it
    /// ourselves -- the alternative (`KF_REPEAT` via
    /// `MapVirtualKey`/wParam) is per-DWORD scancode flags that are
    /// not exposed on the LL hook path.
    std::unordered_map<UINT, bool> m_pressed_chord_keys;
};

/// Resolves the OS-wide modifier mask (Alt/Shift/Ctrl/Win) currently
/// held, in the `MOD_*` constants used by the parsed hotkey table.
/// Pulled out so the hook proc and the matching tests can share a
/// single implementation.
[[nodiscard]] UINT current_modifier_mask() noexcept;

} // namespace yucca::win32::detail
