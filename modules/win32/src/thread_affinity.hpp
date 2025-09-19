#pragma once

/// @file
/// Tiny RAII helper that records the thread which constructed it and
/// asserts every subsequent access happens on the same thread. Used by
/// thread-affinity-bound subsystems (the hotkey registry, the message
/// pump, the focus border) to catch accidental cross-thread access at
/// debug time without per-call locking.

#include <cassert>

#include <windows.h>

namespace yucca::win32::detail
{

class ThreadAffinity final
{
public:
    ThreadAffinity() noexcept : m_owner{GetCurrentThreadId()} {}

    void assert_current() const noexcept
    {
        assert(m_owner == GetCurrentThreadId());
    }

private:
    DWORD m_owner{};
};

} // namespace yucca::win32::detail
