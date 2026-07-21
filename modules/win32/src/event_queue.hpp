#pragma once

/// @file
/// Thread-safe FIFO of `core::Event` instances. Acts as the single ingress
/// point for the win32 backend: command pipe responses, hotkey deliveries,
/// shell-hook notifications, and Win32 win-event callbacks all enqueue
/// here. The actor (Win32Backend::poll_events) drains the queue on each
/// tick. `try_push` is noexcept and swallows allocation failure with a
/// debug log so callers running inside Win32 callback boundaries (which
/// must not throw) can enqueue safely.
///
/// ReconcileRequestedEvent is coalesced at the queue boundary: at most one
/// such event may be in flight at any time. The unfiltered Win32 hook for
/// EVENT_OBJECT_CREATE fires on every new top-level OS window (tooltips,
/// popup menus, IME composition windows, browser child top-levels, OS
/// notifications, etc.) at frequencies that can exceed 10 Hz on a busy
/// desktop. Without coalescing, each create spawned a fresh reconcile and
/// the controller spun continuously, starving real user events. The
/// `m_reconcile_pending` flag is exchanged on push and cleared on drain so
/// new reconciles arriving while one is being processed are accepted (we
/// never lose the "model may have changed" signal), but bursts during the
/// processing of a single reconcile collapse to one follow-up.
///
/// Adjacent WindowDiscoveredEvent instances for the same WindowId coalesce to
/// the freshest facts. Intervening events are a FIFO barrier: lifecycle facts
/// must not move across focus, workspace, reload, or another window's discovery.

#include "yucca/core/event.hpp"

#include <atomic>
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

    /// Returns the running total of ReconcileRequestedEvent pushes that
    /// were coalesced (dropped because one was already in flight). Used
    /// only for diagnostics / focus traces; safe to call from any thread.
    [[nodiscard]] std::uint64_t coalesced_reconcile_count() const noexcept;

private:
    std::mutex m_mutex;
    std::vector<core::Event> m_events;
    std::atomic<bool> m_reconcile_pending{false};
    std::atomic<std::uint64_t> m_coalesced_reconciles{0};
};

} // namespace yucca::win32::detail
