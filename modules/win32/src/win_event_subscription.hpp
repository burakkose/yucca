#pragma once

/// @file
/// RAII handle for `SetWinEventHook`. Subscribes an out-of-context
/// `WINEVENTPROC` to a range of WinEvent codes and tears the
/// subscription down with `UnhookWinEvent` in the destructor. Yucca
/// uses this for foreground / location-change / name-change / cloak
/// transition events so the backend never has to remember to unhook in
/// the various error paths during construction or reload.

#include <stdexcept>

#include "string_utils.hpp"
#include <minwindef.h>
#include <windows.h>
#include <winuser.h>

namespace yucca::win32::detail
{

class WinEventSubscription final
{
public:
    WinEventSubscription() noexcept = default;

    [[nodiscard]] static WinEventSubscription subscribe(
        DWORD event_min,
        DWORD event_max,
        WINEVENTPROC callback
    )
    {
        HWINEVENTHOOK hook = SetWinEventHook(
            event_min,
            event_max,
            nullptr,
            callback,
            0,
            0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
        );
        if(hook == nullptr)
        {
            throw std::runtime_error{last_error_message("failed to subscribe to WinEvent stream")};
        }
        return WinEventSubscription{hook};
    }

    explicit WinEventSubscription(HWINEVENTHOOK hook) noexcept : m_hook{hook} {}

    WinEventSubscription(const WinEventSubscription&) = delete;
    WinEventSubscription& operator=(const WinEventSubscription&) = delete;

    WinEventSubscription(WinEventSubscription&& other) noexcept : m_hook{other.release()} {}

    WinEventSubscription& operator=(WinEventSubscription&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    ~WinEventSubscription()
    {
        reset();
    }

    void reset(HWINEVENTHOOK hook = nullptr) noexcept
    {
        if(m_hook != nullptr)
        {
            UnhookWinEvent(m_hook);
        }
        m_hook = hook;
    }

    [[nodiscard]] HWINEVENTHOOK release() noexcept
    {
        auto* const hook = m_hook;
        m_hook = nullptr;
        return hook;
    }

private:
    HWINEVENTHOOK m_hook{};
};

} // namespace yucca::win32::detail
