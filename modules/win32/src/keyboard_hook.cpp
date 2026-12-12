#include "keyboard_hook.hpp"

#include "yucca/platform/logging.hpp"

#include <atomic>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "string_utils.hpp"
#include <windows.h>
#include <winuser.h>

namespace yucca::win32::detail
{

namespace
{

/// Returns `true` if `virtual_key` is a modifier (Alt/Ctrl/Shift/Win)
/// rather than a chord trigger key. Modifier presses on their own must
/// NOT be enqueued as hotkeys.
[[nodiscard]] bool is_modifier_vk(UINT virtual_key) noexcept
{
    switch(virtual_key)
    {
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_SHIFT:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_CONTROL:
        case VK_LMENU:
        case VK_RMENU:
        case VK_MENU:
        case VK_LWIN:
        case VK_RWIN:
            return true;
        default:
            return false;
    }
}

} // namespace

bool KeyboardHookTable::register_chord(
    std::string binding,
    UINT modifiers,
    UINT virtual_key,
    bool allow_repeat
)
{
    const std::scoped_lock lock{m_mutex};
    const ChordKey key{.modifiers = modifiers, .virtual_key = virtual_key};
    const auto [_, inserted] = m_chords.emplace(
        key,
        ChordMatch{.binding = std::move(binding), .allow_repeat = allow_repeat}
    );
    return inserted;
}

std::optional<ChordMatch> KeyboardHookTable::find_chord(UINT modifiers, UINT virtual_key) const
{
    const std::scoped_lock lock{m_mutex};
    const auto existing =
        m_chords.find(ChordKey{.modifiers = modifiers, .virtual_key = virtual_key});
    if(existing == m_chords.end())
    {
        return std::nullopt;
    }
    return existing->second;
}

void KeyboardHookTable::reset()
{
    const std::scoped_lock lock{m_mutex};
    m_chords.clear();
}

UINT current_modifier_mask() noexcept
{
    UINT mask = 0;
    // High bit set means "currently down" -- the documented contract of
    // GetAsyncKeyState. We deliberately do NOT honor the low bit
    // ("toggled since last call") because it is keyboard-LED state
    // (NumLock/CapsLock/ScrollLock) which has no bearing on chord
    // matching and is racy across processes.
    constexpr auto down_bit = static_cast<SHORT>(0x8000);
    if((GetAsyncKeyState(VK_MENU) & down_bit) != 0)
    {
        mask |= MOD_ALT;
    }
    if((GetAsyncKeyState(VK_CONTROL) & down_bit) != 0)
    {
        mask |= MOD_CONTROL;
    }
    if((GetAsyncKeyState(VK_SHIFT) & down_bit) != 0)
    {
        mask |= MOD_SHIFT;
    }
    if((GetAsyncKeyState(VK_LWIN) & down_bit) != 0 || (GetAsyncKeyState(VK_RWIN) & down_bit) != 0)
    {
        mask |= MOD_WIN;
    }
    return mask;
}

std::atomic<LowLevelKeyboardHook*>& LowLevelKeyboardHook::active_instance() noexcept
{
    static std::atomic<LowLevelKeyboardHook*> instance{nullptr};
    return instance;
}

LowLevelKeyboardHook::LowLevelKeyboardHook(
    KeyboardHookTable& table,
    HookEventSink sink,
    HookPassthroughPredicate should_passthrough
) : m_table{table}, m_sink{std::move(sink)}, m_should_passthrough{std::move(should_passthrough)}
{
    m_affinity.assert_current();

    LowLevelKeyboardHook* expected = nullptr;
    if(!active_instance().compare_exchange_strong(
           expected,
           this,
           std::memory_order_acq_rel,
           std::memory_order_acquire
       ))
    {
        throw std::runtime_error{"another LowLevelKeyboardHook is already installed"};
    }

    m_hook = SetWindowsHookExW(WH_KEYBOARD_LL, &LowLevelKeyboardHook::hook_proc, nullptr, 0);
    if(m_hook == nullptr)
    {
        const auto error = last_error_message("SetWindowsHookExW(WH_KEYBOARD_LL) failed");
        active_instance().store(nullptr, std::memory_order_release);
        throw std::runtime_error{error};
    }

    yucca::logging::log("hook.kbd", "installed");
}

LowLevelKeyboardHook::~LowLevelKeyboardHook()
{
    if(m_hook != nullptr)
    {
        static_cast<void>(UnhookWindowsHookEx(m_hook));
        m_hook = nullptr;
    }
    active_instance().store(nullptr, std::memory_order_release);
}

bool LowLevelKeyboardHook::is_chord_auto_repeat(UINT virtual_key) noexcept
{
    try
    {
        auto existing = m_pressed_chord_keys.find(virtual_key);
        if(existing == m_pressed_chord_keys.end())
        {
            m_pressed_chord_keys.emplace(virtual_key, true);
            return false;
        }
        if(existing->second)
        {
            return true;
        }
        existing->second = true;
        return false;
    }
    catch(...)
    {
        // Allocation failure in the bookkeeping map must not propagate
        // across the Win32 hook ABI. Treat the chord as "first press"
        // so the binding still fires; we lose only the auto-repeat
        // suppression for this key until the table recovers.
        yucca::logging::log("hook.kbd", "auto_repeat_bookkeeping_failed");
        return false;
    }
}

void LowLevelKeyboardHook::note_chord_key_up(UINT virtual_key) noexcept
{
    if(auto existing = m_pressed_chord_keys.find(virtual_key);
       existing != m_pressed_chord_keys.end())
    {
        existing->second = false;
    }
}

LRESULT CALLBACK LowLevelKeyboardHook::hook_proc(int code, WPARAM w_param, LPARAM l_param) noexcept
{
    // The Win32 hook contract: any code < 0 means "do not process,
    // call the next hook". Returning anything else for code < 0 is
    // forbidden by Microsoft's documentation.
    if(code < 0)
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    auto* self = active_instance().load(std::memory_order_acquire);
    if(self == nullptr)
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    // Documented Win32 hook contract: lParam is a `KBDLLHOOKSTRUCT*`
    // for WH_KEYBOARD_LL hooks.
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    const auto* event = reinterpret_cast<const KBDLLHOOKSTRUCT*>(l_param);
    if(event == nullptr)
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    // Skip events we injected ourselves -- otherwise an enqueued
    // hotkey could synthesize another keystroke and the hook would
    // recurse. Nothing in yucca synthesizes keystrokes today, but the
    // guard is cheap and protects future code (e.g., resize mode that
    // sends arrow keys to a window).
    if((event->flags & LLKHF_INJECTED) != 0)
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    const auto virtual_key = static_cast<UINT>(event->vkCode);
    const bool is_key_down = (w_param == WM_KEYDOWN || w_param == WM_SYSKEYDOWN);
    const bool is_key_up = (w_param == WM_KEYUP || w_param == WM_SYSKEYUP);

    if(is_key_up)
    {
        self->note_chord_key_up(virtual_key);
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    if(!is_key_down || is_modifier_vk(virtual_key))
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    const UINT mods = current_modifier_mask();
    auto chord = self->m_table.find_chord(mods, virtual_key);
    if(!chord)
    {
        return CallNextHookEx(nullptr, code, w_param, l_param);
    }

    if(self->m_should_passthrough)
    {
        bool passthrough = false;
        try
        {
            passthrough = self->m_should_passthrough();
        }
        catch(...) // NOLINT(bugprone-empty-catch)
        {
            // Never propagate exceptions across the Win32 hook ABI.
            passthrough = false;
        }
        if(passthrough)
        {
            return CallNextHookEx(nullptr, code, w_param, l_param);
        }
    }

    const bool auto_repeat = self->is_chord_auto_repeat(virtual_key);
    if(auto_repeat && !chord->allow_repeat)
    {
        // Swallow the auto-repeat so the focused app does not see
        // partial chord state (e.g., Alt held + repeated Left would
        // otherwise navigate the app's text cursor while yucca held
        // the swallowed key-down for the first event).
        return 1;
    }

    try
    {
        self->m_sink(*chord);
    }
    catch(...) // NOLINT(bugprone-empty-catch)
    {
        // The hook proc MUST NOT propagate exceptions: the Win32 ABI
        // does not unwind C++ exceptions across SetWindowsHookEx.
        // Treat any sink failure as "still swallow the key" -- the
        // user expects the chord to take precedence over whatever the
        // focused app would do with the key.
    }

    return 1;
}

} // namespace yucca::win32::detail
