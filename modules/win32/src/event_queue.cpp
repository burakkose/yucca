#include "event_queue.hpp"

#include "yucca/core/event.hpp"

#include <exception>
#include <mutex>
#include <utility>
#include <vector>

#include <debugapi.h>

namespace yucca::win32::detail
{

bool EventQueue::try_push(core::Event event) noexcept
{
    try
    {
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
    const std::scoped_lock lock{m_mutex};
    auto drained = std::move(m_events);
    m_events.clear();
    return drained;
}

} // namespace yucca::win32::detail
