#include "yucca/core/command.hpp"

#include <exception>
#include <iostream>
#include <string>
#include <string_view>

#ifdef _WIN32
    #include <array>
    #include <cstddef>
    #include <expected>

    #include "yucca/ipc/ipc.hpp"
    #include <errhandlingapi.h>
    #include <fileapi.h>
    #include <handleapi.h>
    #include <minwindef.h>
    #include <namedpipeapi.h>
    #include <stringapiset.h>
    #include <sysinfoapi.h>
    #include <windows.h>
    #include <winerror.h>
    #include <winnls.h>
    #include <winnt.h>
#endif

namespace
{

[[nodiscard]] std::string join_arguments(int argument_count, char** arguments)
{
    std::string command;
    for(int argument_index = 1; argument_index < argument_count; ++argument_index)
    {
        if(!command.empty())
        {
            command.push_back(' ');
        }
        command += arguments[argument_index];
    }
    return command;
}

#ifdef _WIN32

[[nodiscard]] std::string wide_to_utf8(std::wstring_view text)
{
    if(text.empty())
    {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if(required <= 0)
    {
        return {};
    }
    std::string result(static_cast<std::size_t>(required), '\0');
    static_cast<void>(WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        required,
        nullptr,
        nullptr
    ));
    return result;
}

[[nodiscard]] std::string last_error_message(std::string_view prefix)
{
    const DWORD error = GetLastError();
    std::array<wchar_t, 1024> buffer{};
    const DWORD size = FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        buffer.data(),
        static_cast<DWORD>(buffer.size()),
        nullptr
    );

    std::string message{prefix};
    message += " (";
    message += std::to_string(error);
    message += ')';
    if(size != 0)
    {
        message += ": ";
        message += wide_to_utf8(std::wstring_view{buffer.data(), size});
    }
    return message;
}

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

[[nodiscard]] std::expected<KernelHandle, std::string> open_command_pipe()
{
    constexpr DWORD retry_timeout_ms = 100;
    constexpr ULONGLONG total_timeout_ms = 2000;
    const ULONGLONG deadline = GetTickCount64() + total_timeout_ms;

    while(GetTickCount64() <= deadline)
    {
        KernelHandle pipe{CreateFileW(
            yucca::ipc::command_pipe_name,
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr
        )};
        if(pipe)
        {
            DWORD mode = PIPE_READMODE_MESSAGE;
            if(SetNamedPipeHandleState(pipe.get(), &mode, nullptr, nullptr) == FALSE)
            {
                return std::unexpected{last_error_message("failed to set pipe read mode")};
            }
            return pipe;
        }

        const DWORD error = GetLastError();
        if(error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND)
        {
            return std::unexpected{last_error_message("failed to open pipe")};
        }
        static_cast<void>(WaitNamedPipeW(yucca::ipc::command_pipe_name, retry_timeout_ms));
    }

    return std::unexpected{"yucca daemon is not accepting yuccactl commands"};
}

[[nodiscard]] std::expected<std::string, std::string> read_pipe_response(HANDLE pipe)
{
    std::array<char, 1024> buffer{};
    DWORD bytes_read{};
    if(ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes_read, nullptr)
       == FALSE)
    {
        return std::unexpected{last_error_message("failed to read response")};
    }
    return std::string{buffer.data(), bytes_read};
}

[[nodiscard]] std::expected<void, std::string> send_command_to_daemon(std::string_view command_text)
{
    if(command_text.size() > yucca::ipc::max_command_bytes)
    {
        return std::unexpected{"command exceeds yuccactl message limit"};
    }

    auto pipe = open_command_pipe();
    if(!pipe)
    {
        return std::unexpected{pipe.error()};
    }

    DWORD bytes_written{};
    if(WriteFile(
           pipe->get(),
           command_text.data(),
           static_cast<DWORD>(command_text.size()),
           &bytes_written,
           nullptr
       ) == FALSE
       || bytes_written != static_cast<DWORD>(command_text.size()))
    {
        return std::unexpected{last_error_message("failed to write command")};
    }

    auto response = read_pipe_response(pipe->get());
    if(!response)
    {
        return std::unexpected{response.error()};
    }
    if(*response == yucca::ipc::ok_response)
    {
        return {};
    }
    return std::unexpected{*response};
}

#endif

} // namespace

int main(int argument_count, char** arguments)
{
    try
    {
        // Surface `yuccactl --version` / `-V` before joining-and-parsing the
        // command stream so the version flag works even when the daemon is
        // not running (no pipe to dial, no parse error to swallow).
        for(int index = 1; index < argument_count; ++index)
        {
            const std::string_view argument{arguments[index]};
            if(argument == "--version" || argument == "-V")
            {
                std::cout << "yuccactl " << YUCCA_VERSION_STRING << '\n';
                return 0;
            }
        }

        const auto command_text = join_arguments(argument_count, arguments);
        auto command = yucca::core::parse_command(command_text);
        if(!command)
        {
            std::cerr << command.error().message << '\n';
            return 2;
        }

#ifdef _WIN32
        // Client-side parsing is only an early diagnostic; the daemon reparses the
        // command before queuing it into the window-manager actor.
        auto sent = send_command_to_daemon(command_text);
        if(!sent)
        {
            std::cerr << sent.error() << '\n';
            return 3;
        }
        std::cout << "sent " << yucca::core::command_name(*command) << '\n';
#else
        std::cout << "parsed " << yucca::core::command_name(*command)
                  << "; yuccactl IPC is available on Windows builds\n";
#endif
        return 0;
    }
    catch(const std::exception& exception)
    {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
