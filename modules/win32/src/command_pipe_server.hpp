#pragma once

/// @file
/// Background named-pipe server that accepts yuccactl client commands,
/// parses them via `core::parse_command`, enqueues the resulting
/// `CommandReceivedEvent` onto the backend's `EventQueue`, and posts a
/// `WM_NULL` to the message-only wake window so the main thread's
/// `GetMessage` loop drains the queue without polling. Each connection
/// is single-shot (`PIPE_TYPE_MESSAGE` + max-bounded payload); the
/// server loop creates one pipe instance per client to keep the
/// daemon's reconnect path stateless. The server keeps each endpoint connected
/// until the client consumes its response and closes, using a stop-cancellable
/// wait so acknowledgement delivery cannot make daemon shutdown hang. Lifetime is owned by
/// `Win32Backend::Impl`; `start` may only be called once, and `stop`
/// (called from the destructor) is idempotent.

#include <thread>

#include "event_queue.hpp"
#include "kernel_handle.hpp"
#include <minwindef.h>
#include <windows.h>

namespace yucca::win32::detail
{

class CommandPipeServer final
{
public:
    CommandPipeServer() = default;
    CommandPipeServer(const CommandPipeServer&) = delete;
    CommandPipeServer(CommandPipeServer&&) = delete;
    CommandPipeServer& operator=(const CommandPipeServer&) = delete;
    CommandPipeServer& operator=(CommandPipeServer&&) = delete;

    ~CommandPipeServer()
    {
        stop();
    }

    /// Spawns the background server thread. Throws `std::runtime_error`
    /// when the stop event or the first pipe instance cannot be
    /// created, or when called twice on the same instance.
    void start(HWND wake_window, EventQueue& queue);

    /// Signals the worker thread to stop, joins, and releases the stop
    /// event. Idempotent and noexcept.
    void stop() noexcept;

private:
    KernelHandle m_stop_event;
    std::jthread m_thread;
};

} // namespace yucca::win32::detail
