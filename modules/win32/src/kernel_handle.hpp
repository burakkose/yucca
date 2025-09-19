#pragma once

/// @file
/// Header-only RAII wrapper for any `HANDLE` released via `CloseHandle`.
/// `CloseHandle` is the only cleanup primitive needed for kernel objects
/// (events, mutexes, pipes, processes, threads, named pipe instances) that
/// the win32 backend creates, so a single template-free class covers every
/// site without forcing the broader COM-style `ComPtr` interface on
/// callers that just need an `HANDLE`.
///
/// Treat `nullptr` and `INVALID_HANDLE_VALUE` as "empty" -- different
/// Win32 APIs return one or the other on failure and downstream code only
/// cares about the "do we have a valid handle" question.

#include <windows.h>

namespace yucca::win32::detail
{

class KernelHandle final
{
public:
    KernelHandle() noexcept = default;

    explicit KernelHandle(HANDLE handle) noexcept : m_handle{handle} {}

    KernelHandle(const KernelHandle&) = delete;
    KernelHandle& operator=(const KernelHandle&) = delete;

    KernelHandle(KernelHandle&& other) noexcept : m_handle{other.release()} {}

    KernelHandle& operator=(KernelHandle&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    ~KernelHandle()
    {
        reset();
    }

    [[nodiscard]] HANDLE get() const noexcept
    {
        return m_handle;
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE;
    }

    void reset(HANDLE handle = nullptr) noexcept
    {
        if(*this)
        {
            CloseHandle(m_handle);
        }
        m_handle = handle;
    }

    [[nodiscard]] HANDLE release() noexcept
    {
        auto* const handle = m_handle;
        m_handle = nullptr;
        return handle;
    }

private:
    HANDLE m_handle{};
};

} // namespace yucca::win32::detail
