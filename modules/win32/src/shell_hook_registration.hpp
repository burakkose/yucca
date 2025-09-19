#pragma once

/// @file
/// RAII handle for `RegisterShellHookWindow`. The shell hook delivers
/// `HSHELL_*` notifications (window created / destroyed / activated /
/// flashed) to the registered HWND, complementing the WinEvent stream
/// for state changes that WinEvent does not report directly. The
/// destructor calls `DeregisterShellHookWindow` so torn-down daemons
/// do not leave a dangling registration that would silently swallow
/// shell messages from a future Yucca session bound to the same HWND
/// recycled by Windows.

#include <stdexcept>

#include "string_utils.hpp"
#include <minwindef.h>
#include <windows.h>
#include <winuser.h>

namespace yucca::win32::detail
{

class ShellHookRegistration final
{
public:
    ShellHookRegistration() noexcept = default;

    [[nodiscard]] static ShellHookRegistration register_for(HWND window)
    {
        if(RegisterShellHookWindow(window) == FALSE)
        {
            throw std::runtime_error{last_error_message("failed to register shell hook window")};
        }
        return ShellHookRegistration{window};
    }

    ShellHookRegistration(const ShellHookRegistration&) = delete;
    ShellHookRegistration& operator=(const ShellHookRegistration&) = delete;

    ShellHookRegistration(ShellHookRegistration&& other) noexcept : m_window{other.release()} {}

    ShellHookRegistration& operator=(ShellHookRegistration&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    ~ShellHookRegistration()
    {
        reset();
    }

    void reset(HWND window = nullptr) noexcept
    {
        if(m_window != nullptr)
        {
            static_cast<void>(DeregisterShellHookWindow(m_window));
        }
        m_window = window;
    }

private:
    explicit ShellHookRegistration(HWND window) noexcept : m_window{window} {}

    [[nodiscard]] HWND release() noexcept
    {
        auto* const window = m_window;
        m_window = nullptr;
        return window;
    }

    HWND m_window{};
};

} // namespace yucca::win32::detail
