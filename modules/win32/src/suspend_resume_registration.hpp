#pragma once

/// @file
/// RAII handle for `RegisterSuspendResumeNotification`. Message-only
/// windows (`HWND_MESSAGE` parent) do NOT receive `WM_POWERBROADCAST`
/// from the system broadcast path -- only top-level windows do, by
/// default. Suspend / resume notifications via this API are the
/// supported way to route those messages to a specific HWND regardless
/// of parent topology. Required so the daemon can detect system resume
/// from sleep and recover stale immersive-shell COM interfaces plus
/// reflow layout against the (potentially changed) monitor
/// configuration. Falls back to a no-op handle on pre-Windows-8 hosts
/// where the API is missing -- the daemon still boots, the user just
/// has to `yuccactl reload` after wake.

#include <minwindef.h>
#include <windows.h>

namespace yucca::win32::detail
{

class SuspendResumeRegistration final
{
public:
    SuspendResumeRegistration() noexcept = default;

    [[nodiscard]] static SuspendResumeRegistration register_for(HWND window)
    {
        HPOWERNOTIFY handle =
            RegisterSuspendResumeNotification(window, DEVICE_NOTIFY_WINDOW_HANDLE);
        if(handle == nullptr)
        {
            // Non-fatal: very old Windows (pre-8) lacks this API. We
            // still want the daemon to boot; sleep recovery just
            // won't work automatically and the user would need to
            // `yuccactl reload` manually after wake. Log via stderr at
            // the call site if needed.
            return SuspendResumeRegistration{};
        }
        return SuspendResumeRegistration{handle};
    }

    SuspendResumeRegistration(const SuspendResumeRegistration&) = delete;
    SuspendResumeRegistration& operator=(const SuspendResumeRegistration&) = delete;

    SuspendResumeRegistration(SuspendResumeRegistration&& other) noexcept :
        m_handle{other.release()}
    {
    }

    SuspendResumeRegistration& operator=(SuspendResumeRegistration&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    ~SuspendResumeRegistration()
    {
        reset();
    }

    void reset(HPOWERNOTIFY handle = nullptr) noexcept
    {
        if(m_handle != nullptr)
        {
            static_cast<void>(UnregisterSuspendResumeNotification(m_handle));
        }
        m_handle = handle;
    }

private:
    explicit SuspendResumeRegistration(HPOWERNOTIFY handle) noexcept : m_handle{handle} {}

    [[nodiscard]] HPOWERNOTIFY release() noexcept
    {
        auto* const handle = m_handle;
        m_handle = nullptr;
        return handle;
    }

    HPOWERNOTIFY m_handle{};
};

} // namespace yucca::win32::detail
