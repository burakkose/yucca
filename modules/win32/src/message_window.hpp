#pragma once

/// @file
/// RAII wrapper around a message-only HWND (`HWND_MESSAGE` parent).
/// Message-only windows do not appear in the taskbar, the Alt+Tab
/// chain, or `EnumWindows` results -- exactly what Yucca wants for
/// the hidden event-pump host that receives WinEvent / shell-hook /
/// timer / power-broadcast messages. The wrapper centralizes the
/// `RegisterClassEx + CreateWindowEx` boilerplate (with the
/// `ERROR_CLASS_ALREADY_EXISTS` allowance so reloads in the same
/// process do not throw), stashes an opaque owner pointer via
/// `lpParam` so the WNDPROC can recover its host on each callback,
/// and destroys the window in the destructor.

#include <stdexcept>

#include "string_utils.hpp"
#include <libloaderapi.h>
#include <minwindef.h>
#include <windows.h>
#include <winerror.h>
#include <winuser.h>

namespace yucca::win32::detail
{

class MessageWindow final
{
public:
    MessageWindow() noexcept = default;

    [[nodiscard]] static MessageWindow create(
        const wchar_t* class_name,
        WNDPROC window_proc,
        void* owner
    )
    {
        WNDCLASSEXW const window_class{
            .cbSize = sizeof(WNDCLASSEXW),
            .style = 0,
            .lpfnWndProc = window_proc,
            .cbClsExtra = 0,
            .cbWndExtra = 0,
            .hInstance = GetModuleHandleW(nullptr),
            .hIcon = nullptr,
            .hCursor = nullptr,
            .hbrBackground = nullptr,
            .lpszMenuName = nullptr,
            .lpszClassName = class_name,
            .hIconSm = nullptr,
        };

        SetLastError(ERROR_SUCCESS);
        const ATOM registered = RegisterClassExW(&window_class);
        if(registered == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        {
            throw std::runtime_error{last_error_message("failed to register message window class")};
        }

        HWND window = CreateWindowExW(
            0,
            class_name,
            L"yucca",
            0,
            0,
            0,
            0,
            0,
            HWND_MESSAGE,
            nullptr,
            GetModuleHandleW(nullptr),
            owner
        );
        if(window == nullptr)
        {
            throw std::runtime_error{last_error_message("failed to create message window")};
        }
        return MessageWindow{window};
    }

    explicit MessageWindow(HWND window) noexcept : m_window{window} {}

    MessageWindow(const MessageWindow&) = delete;
    MessageWindow& operator=(const MessageWindow&) = delete;

    MessageWindow(MessageWindow&& other) noexcept : m_window{other.release()} {}

    MessageWindow& operator=(MessageWindow&& other) noexcept
    {
        if(this != &other)
        {
            reset(other.release());
        }
        return *this;
    }

    ~MessageWindow()
    {
        reset();
    }

    [[nodiscard]] HWND native_handle() const noexcept
    {
        return m_window;
    }

    [[nodiscard]] bool is(HWND window) const noexcept
    {
        return m_window == window;
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return m_window != nullptr;
    }

    void reset(HWND window = nullptr) noexcept
    {
        if(m_window != nullptr)
        {
            SetWindowLongPtrW(m_window, GWLP_USERDATA, 0);
            DestroyWindow(m_window);
        }
        m_window = window;
    }

    [[nodiscard]] HWND release() noexcept
    {
        auto* const window = m_window;
        m_window = nullptr;
        return window;
    }

private:
    HWND m_window{};
};

} // namespace yucca::win32::detail
