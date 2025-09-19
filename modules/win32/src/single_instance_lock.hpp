#pragma once

/// @file
/// RAII wrapper around a named-mutex single-instance guard. Yucca is a
/// global window manager: running two daemons against the same desktop
/// would have them stomping on each other's layout decisions. This
/// class creates a session-scoped named mutex on construction and
/// detects the "already exists" race so the second invocation can
/// throw with a clear message instead of silently misbehaving. The
/// mutex is released and the handle closed in the destructor so a
/// crashed first daemon does not lock its session out of restarting.

#include <stdexcept>
#include <utility>

#include "kernel_handle.hpp"
#include "string_utils.hpp"
#include <minwindef.h>
#include <windows.h>
#include <winerror.h>

namespace yucca::win32::detail
{

class SingleInstanceLock final
{
public:
    SingleInstanceLock() noexcept = default;

    [[nodiscard]] static SingleInstanceLock create(const wchar_t* name)
    {
        SetLastError(ERROR_SUCCESS);
        KernelHandle handle{CreateMutexW(nullptr, TRUE, name)};
        if(!handle)
        {
            throw std::runtime_error{last_error_message("failed to create instance mutex")};
        }
        if(GetLastError() == ERROR_ALREADY_EXISTS)
        {
            throw std::runtime_error{"another yucca instance is already running"};
        }
        return SingleInstanceLock{std::move(handle)};
    }

    SingleInstanceLock(const SingleInstanceLock&) = delete;
    SingleInstanceLock& operator=(const SingleInstanceLock&) = delete;
    SingleInstanceLock(SingleInstanceLock&&) noexcept = default;
    SingleInstanceLock& operator=(SingleInstanceLock&&) noexcept = default;
    ~SingleInstanceLock()
    {
        reset();
    }

    void reset() noexcept
    {
        if(m_handle)
        {
            ReleaseMutex(m_handle.get());
            m_handle.reset();
        }
    }

private:
    explicit SingleInstanceLock(KernelHandle handle) noexcept : m_handle{std::move(handle)} {}

    KernelHandle m_handle;
};

} // namespace yucca::win32::detail
