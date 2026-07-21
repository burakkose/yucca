#include "event_queue.hpp"

#include "yucca/core/event.hpp"

#include <atomic>
#include <cstdint>
#include <exception>
#include <mutex>
#include <utility>
#include <variant>
#include <vector>

#include <debugapi.h>

namespace yucca::win32::detail
{

bool EventQueue::try_push(core::Event event) noexcept
{
    try
    {
        if(const auto* discovered = std::get_if<core::WindowDiscoveredEvent>(&event))
        {
            const std::scoped_lock lock{m_mutex};
            if(!m_events.empty())
            {
                const auto* existing = std::get_if<core::WindowDiscoveredEvent>(&m_events.back());
                if(existing != nullptr && existing->window == discovered->window)
                {
                    m_events.back() = std::move(event);
                    return true;
                }
            }
            m_events.push_back(std::move(event));
            return true;
        }

        if(std::holds_alternative<core::ReconcileRequestedEvent>(event))
        {
            // Reconcile coalescing: at most one reconcile in flight. If the
            // flag is already true, a reconcile is either still queued or
            // about to be drained by the actor; another would be redundant
            // because reconcile_windows() walks every top-level OS window
            // unconditionally. Counting drops is purely diagnostic.
            const bool already_pending =
                m_reconcile_pending.exchange(true, std::memory_order_acq_rel);
            if(already_pending)
            {
                m_coalesced_reconciles.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        }

        const std::scoped_lock lock{m_mutex};
        m_events.push_back(std::move(event));
        return true;
    }
    catch(const std::exception& exception)
    {
        OutputDebugStringA("Yucca failed to enqueue event: ");
        OutputDebugStringA(exception.what());
        OutputDebugStringA("\n");
        return false;
    }
    catch(...)
    {
        OutputDebugStringA("Yucca failed to enqueue event\n");
        return false;
    }
}

std::vector<core::Event> EventQueue::drain()
{
    std::vector<core::Event> drained;
    {
        const std::scoped_lock lock{m_mutex};
        drained = std::move(m_events);
        m_events.clear();
    }
    // Clearing after the lock ensures the in-flight reconcile is already
    // owned by the caller before a new one can be enqueued. Any reconcile
    // request that races in between is accepted and processed on the next
    // drain — we never drop a reconcile that arrived after we made the
    // queue empty.
    m_reconcile_pending.store(false, std::memory_order_release);
    return drained;
}

std::uint64_t EventQueue::coalesced_reconcile_count() const noexcept
{
    return m_coalesced_reconciles.load(std::memory_order_relaxed);
}

} // namespace yucca::win32::detail
