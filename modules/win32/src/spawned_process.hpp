#pragma once

/// @file
/// RAII wrapper around a `PROCESS_INFORMATION` filled by `CreateProcess*`.
/// Owns the process and thread handles returned by Windows so callers do
/// not have to remember the two `CloseHandle` calls (and which one to
/// reach for first) every time they spawn a child process. Construction
/// yields an empty handle pair; the caller passes `out()` to
/// `CreateProcess*` to receive the OS-allocated handles, then either
/// drops the wrapper (handles closed in the destructor) or calls
/// `close()` early. Move-disabled because every concrete use site stores
/// the wrapper in a local scope; the absence of move silences any
/// accidental ownership transfer that would orphan the handles.

#include <handleapi.h>
#include <minwindef.h>
#include <windows.h>

namespace yucca::win32::detail
{

class SpawnedProcess final
{
public:
    SpawnedProcess() = default;
    SpawnedProcess(const SpawnedProcess&) = delete;
    SpawnedProcess(SpawnedProcess&&) = delete;
    SpawnedProcess& operator=(const SpawnedProcess&) = delete;
    SpawnedProcess& operator=(SpawnedProcess&&) = delete;

    ~SpawnedProcess()
    {
        close();
    }

    [[nodiscard]] PROCESS_INFORMATION* out() noexcept
    {
        return &m_process;
    }

    void close() noexcept
    {
        if(m_process.hThread != nullptr)
        {
            CloseHandle(m_process.hThread);
            m_process.hThread = nullptr;
        }
        if(m_process.hProcess != nullptr)
        {
            CloseHandle(m_process.hProcess);
            m_process.hProcess = nullptr;
        }
    }

private:
    PROCESS_INFORMATION m_process{};
};

} // namespace yucca::win32::detail
