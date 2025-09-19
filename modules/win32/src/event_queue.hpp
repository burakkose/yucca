#pragma once

/// @file
/// Thread-safe FIFO of `core::Event` instances. Acts as the single ingress
/// point for the win32 backend: command pipe responses, hotkey deliveries,
/// shell-hook notifications, and Win32 win-event callbacks all enqueue
/// here. The actor (Win32Backend::poll_events) drains the queue on each
/// tick. `try_push` is noexcept and swallows allocation failure with a
/// debug log so callers running inside Win32 callback boundaries (which
/// must not throw) can enqueue safely.

#include "yucca/core/event.hpp"

#include <mutex>
#include <vector>

namespace yucca::win32::detail
{

class EventQueue final
{
public:
    EventQueue() = default;
    ~EventQueue() = default;
    EventQueue(const EventQueue&) = delete;
    EventQueue(EventQueue&&) = delete;
    EventQueue& operator=(const EventQueue&) = delete;
    EventQueue& operator=(EventQueue&&) = delete;

    [[nodiscard]] bool try_push(core::Event event) noexcept;
    [[nodiscard]] std::vector<core::Event> drain();

private:
    std::mutex m_mutex;
    std::vector<core::Event> m_events;
};

} // namespace yucca::win32::detail
