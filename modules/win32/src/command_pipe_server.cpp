#include "command_pipe_server.hpp"

#include "yucca/core/command.hpp"
#include "yucca/core/event.hpp"
#include "yucca/platform/logging.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "event_queue.hpp"
#include "kernel_handle.hpp"
#include "string_utils.hpp"
#include "yucca/ipc/ipc.hpp"
#include <errhandlingapi.h>
#include <fileapi.h>
#include <handleapi.h>
#include <ioapiset.h>
#include <minwinbase.h>
#include <minwindef.h>
#include <namedpipeapi.h>
#include <synchapi.h>
#include <winerror.h>

namespace yucca::win32::detail
{

namespace
{

[[nodiscard]] std::expected<KernelHandle, std::string> create_manual_reset_event()
{
    KernelHandle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if(!event)
    {
        return std::unexpected{last_error_message("failed to create pipe event")};
    }
    return event;
}

[[nodiscard]] std::expected<KernelHandle, std::string> create_command_pipe(bool first_instance)
{
    DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if(first_instance)
    {
        open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    }

    KernelHandle pipe{CreateNamedPipeW(
        ipc::command_pipe_name,
        open_mode,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        static_cast<DWORD>(ipc::max_command_bytes),
        static_cast<DWORD>(ipc::max_command_bytes),
        0,
        nullptr
    )};
    if(!pipe)
    {
        return std::unexpected{last_error_message("failed to create command pipe")};
    }
    return pipe;
}

enum class PipeIoStatus : std::uint8_t
{
    completed,
    stopped,
    failed,
    too_large,
};

struct PipeIoResult final
{
    PipeIoStatus status{PipeIoStatus::failed};
    DWORD bytes{};
    std::string message;
};

[[nodiscard]] PipeIoResult wait_for_pending_pipe_io(
    HANDLE pipe,
    OVERLAPPED& overlapped,
    HANDLE event,
    HANDLE stop_event
)
{
    const std::array handles{stop_event, event};
    const DWORD wait =
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
    if(wait == WAIT_OBJECT_0)
    {
        static_cast<void>(CancelIo(pipe));
        DWORD ignored_bytes{};
        static_cast<void>(GetOverlappedResult(pipe, &overlapped, &ignored_bytes, TRUE));
        return PipeIoResult{
            .status = PipeIoStatus::stopped,
            .bytes = 0,
            .message = {},
        };
    }
    if(wait != WAIT_OBJECT_0 + 1)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = last_error_message("failed to wait for pipe I/O"),
        };
    }

    DWORD bytes{};
    if(GetOverlappedResult(pipe, &overlapped, &bytes, FALSE) == FALSE)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = last_error_message("pipe I/O failed"),
        };
    }
    return PipeIoResult{
        .status = PipeIoStatus::completed,
        .bytes = bytes,
        .message = {},
    };
}

[[nodiscard]] PipeIoResult connect_command_pipe(HANDLE pipe, HANDLE stop_event)
{
    auto event = create_manual_reset_event();
    if(!event)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = event.error(),
        };
    }

    OVERLAPPED overlapped{};
    overlapped.hEvent = event->get();
    if(ConnectNamedPipe(pipe, &overlapped) != FALSE)
    {
        return PipeIoResult{
            .status = PipeIoStatus::completed,
            .bytes = 0,
            .message = {},
        };
    }

    const DWORD error = GetLastError();
    if(error == ERROR_PIPE_CONNECTED)
    {
        return PipeIoResult{
            .status = PipeIoStatus::completed,
            .bytes = 0,
            .message = {},
        };
    }
    if(error != ERROR_IO_PENDING)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = last_error_message("failed to connect command pipe"),
        };
    }
    return wait_for_pending_pipe_io(pipe, overlapped, event->get(), stop_event);
}

[[nodiscard]] PipeIoResult read_command_message(
    HANDLE pipe,
    HANDLE stop_event,
    std::span<char> buffer
)
{
    auto event = create_manual_reset_event();
    if(!event)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = event.error(),
        };
    }

    OVERLAPPED overlapped{};
    overlapped.hEvent = event->get();
    if(ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &overlapped)
       != FALSE)
    {
        DWORD bytes{};
        if(GetOverlappedResult(pipe, &overlapped, &bytes, FALSE) == FALSE)
        {
            return PipeIoResult{
                .status = PipeIoStatus::failed,
                .message = last_error_message("failed to read command pipe"),
            };
        }
        return PipeIoResult{
            .status = PipeIoStatus::completed,
            .bytes = bytes,
            .message = {},
        };
    }

    const DWORD error = GetLastError();
    if(error == ERROR_MORE_DATA)
    {
        return PipeIoResult{
            .status = PipeIoStatus::too_large,
            .bytes = 0,
            .message = {},
        };
    }
    if(error != ERROR_IO_PENDING)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = last_error_message("failed to read command pipe"),
        };
    }
    return wait_for_pending_pipe_io(pipe, overlapped, event->get(), stop_event);
}

[[nodiscard]] PipeIoResult write_pipe_response(
    HANDLE pipe,
    HANDLE stop_event,
    std::string_view response
)
{
    auto event = create_manual_reset_event();
    if(!event)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = event.error(),
        };
    }

    OVERLAPPED overlapped{};
    overlapped.hEvent = event->get();
    if(WriteFile(pipe, response.data(), static_cast<DWORD>(response.size()), nullptr, &overlapped)
       != FALSE)
    {
        return PipeIoResult{
            .status = PipeIoStatus::completed,
            .bytes = static_cast<DWORD>(response.size()),
            .message = {},
        };
    }

    const DWORD error = GetLastError();
    if(error != ERROR_IO_PENDING)
    {
        return PipeIoResult{
            .status = PipeIoStatus::failed,
            .message = last_error_message("failed to write command response"),
        };
    }
    return wait_for_pending_pipe_io(pipe, overlapped, event->get(), stop_event);
}

[[nodiscard]] std::string pipe_error_response(std::string_view message)
{
    std::string response{ipc::error_response_prefix};
    response += message;
    if(response.empty() || response.back() != '\n')
    {
        response.push_back('\n');
    }
    return response;
}

enum class ServeResult : std::uint8_t
{
    keep_running,
    stopped,
};

[[nodiscard]] ServeResult serve_once(
    HANDLE pipe,
    HANDLE stop_event,
    HWND wake_window,
    EventQueue& queue
)
{
    const auto connected = connect_command_pipe(pipe, stop_event);
    if(connected.status == PipeIoStatus::stopped)
    {
        return ServeResult::stopped;
    }
    if(connected.status != PipeIoStatus::completed)
    {
        return ServeResult::keep_running;
    }

    std::vector<char> buffer(ipc::max_command_bytes + 1U);
    const auto read = read_command_message(pipe, stop_event, std::span<char>{buffer});
    if(read.status == PipeIoStatus::stopped)
    {
        return ServeResult::stopped;
    }

    std::string response;
    if(read.status == PipeIoStatus::too_large || read.bytes > ipc::max_command_bytes)
    {
        response = pipe_error_response("command exceeds pipe message limit");
    }
    else if(read.status != PipeIoStatus::completed)
    {
        response = pipe_error_response(read.message);
    }
    else
    {
        const std::string_view command_text{buffer.data(), read.bytes};
        auto command = core::parse_command(command_text);
        if(!command)
        {
            response = pipe_error_response(command.error().message);
        }
        else
        {
            if(queue.try_push(
                   core::CommandReceivedEvent{
                       .command = *std::move(command),
                   }
               ))
            {
                yucca::logging::log("pipe.enqueue", "text=\"{}\"", command_text);
                static_cast<void>(PostMessageW(wake_window, WM_NULL, 0, 0));
                response = std::string{ipc::ok_response};
            }
            else
            {
                response = pipe_error_response("failed to enqueue command event");
            }
        }
    }

    const auto written = write_pipe_response(pipe, stop_event, response);
    if(written.status == PipeIoStatus::stopped)
    {
        return ServeResult::stopped;
    }
    if(written.status == PipeIoStatus::completed)
    {
        // Keep the endpoint connected until the single-shot client consumes
        // the response and closes. Unlike FlushFileBuffers, this overlapped
        // wait remains cancellable through stop_event during daemon teardown.
        std::array<char, 1> unexpected_follow_up{};
        const auto client_finished =
            read_command_message(pipe, stop_event, std::span<char>{unexpected_follow_up});
        if(client_finished.status == PipeIoStatus::stopped)
        {
            return ServeResult::stopped;
        }
    }
    return ServeResult::keep_running;
}

void run_server_loop(
    const std::stop_token& stop_token,
    HWND wake_window,
    EventQueue& queue,
    KernelHandle pipe,
    HANDLE stop_event
)
{
    while(!stop_token.stop_requested() && pipe)
    {
        const auto served = serve_once(pipe.get(), stop_event, wake_window, queue);
        static_cast<void>(DisconnectNamedPipe(pipe.get()));
        pipe.reset();
        if(served == ServeResult::stopped || stop_token.stop_requested())
        {
            break;
        }

        auto next_pipe = create_command_pipe(false);
        if(!next_pipe)
        {
            break;
        }
        pipe = std::move(*next_pipe);
    }
}

} // namespace

void CommandPipeServer::start(HWND wake_window, EventQueue& queue)
{
    if(m_thread.joinable())
    {
        throw std::runtime_error{"command pipe server already started"};
    }

    auto stop_event = create_manual_reset_event();
    if(!stop_event)
    {
        throw std::runtime_error{stop_event.error()};
    }
    auto pipe = create_command_pipe(true);
    if(!pipe)
    {
        throw std::runtime_error{pipe.error()};
    }

    m_stop_event = std::move(*stop_event);
    m_thread = std::jthread{
        [this, wake_window, &queue, pipe = std::move(*pipe)](
            const std::stop_token& stop_token
        ) mutable
        {
            run_server_loop(stop_token, wake_window, queue, std::move(pipe), m_stop_event.get());
        }
    };
}

void CommandPipeServer::stop() noexcept
{
    if(!m_thread.joinable())
    {
        return;
    }

    m_thread.request_stop();
    if(m_stop_event)
    {
        static_cast<void>(SetEvent(m_stop_event.get()));
    }
    m_thread.join();
    m_stop_event.reset();
}

} // namespace yucca::win32::detail
