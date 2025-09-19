#include "geometry.hpp"

#include "yucca/core/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "kernel_handle.hpp"
#include "string_utils.hpp"
#include <dwmapi.h>
#include <minwindef.h>
#include <processthreadsapi.h>
#include <windef.h>
#include <windows.h>
#include <winerror.h>
#include <winnt.h>

namespace yucca::win32::detail
{

namespace
{

constexpr DWORD process_query_flags = PROCESS_QUERY_LIMITED_INFORMATION;

} // namespace

core::Rect rect_from_win32(const RECT& rect) noexcept
{
    return core::Rect{
        static_cast<int>(rect.left),
        static_cast<int>(rect.top),
        static_cast<int>(rect.right - rect.left),
        static_cast<int>(rect.bottom - rect.top),
    };
}

RECT rect_to_win32(const core::Rect& rect) noexcept
{
    return RECT{
        .left = static_cast<LONG>(rect.x()),
        .top = static_cast<LONG>(rect.y()),
        .right = static_cast<LONG>(rect.right()),
        .bottom = static_cast<LONG>(rect.bottom()),
    };
}

std::string window_text(HWND window)
{
    const int length = GetWindowTextLengthW(window);
    if(length <= 0)
    {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(length), L'\0');
    const int copied = GetWindowTextW(window, text.data(), length + 1);
    if(copied <= 0)
    {
        return {};
    }
    text.resize(static_cast<std::size_t>(copied));
    return wide_to_utf8(text);
}

std::string class_name(HWND window)
{
    std::array<wchar_t, 256> buffer{};
    const int copied = GetClassNameW(window, buffer.data(), static_cast<int>(buffer.size()));
    if(copied <= 0)
    {
        return {};
    }
    return wide_to_utf8(std::wstring_view{buffer.data(), static_cast<std::size_t>(copied)});
}

std::string process_name(HWND window)
{
    if(IsWindow(window) == FALSE)
    {
        return {};
    }

    DWORD process_id = 0;
    static_cast<void>(GetWindowThreadProcessId(window, &process_id));
    if(process_id == 0)
    {
        return {};
    }

    const KernelHandle process{OpenProcess(process_query_flags, FALSE, process_id)};
    if(!process)
    {
        return {};
    }

    std::array<wchar_t, 32768> path{};
    auto size = static_cast<DWORD>(path.size());
    std::string result;
    if(QueryFullProcessImageNameW(process.get(), 0, path.data(), &size) != FALSE)
    {
        const std::wstring_view full_path{path.data(), size};
        const auto slash = full_path.find_last_of(L"\\/");
        result = wide_to_utf8(
            slash == std::wstring_view::npos ? full_path : full_path.substr(slash + 1)
        );
    }
    return result;
}

bool is_cloaked(HWND window) noexcept
{
    DWORD cloaked = 0;
    const HRESULT result =
        DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, static_cast<DWORD>(sizeof(cloaked)));
    return SUCCEEDED(result) && cloaked != 0;
}

std::optional<RECT> extended_frame_bounds(HWND window) noexcept
{
    RECT frame{};
    const HRESULT result = DwmGetWindowAttribute(
        window,
        DWMWA_EXTENDED_FRAME_BOUNDS,
        &frame,
        static_cast<DWORD>(sizeof(frame))
    );
    if(FAILED(result))
    {
        return std::nullopt;
    }
    return frame;
}

std::optional<core::Rect> visible_frame_rect(HWND window) noexcept
{
    if(const auto frame = extended_frame_bounds(window))
    {
        return rect_from_win32(*frame);
    }

    RECT window_rect{};
    if(GetWindowRect(window, &window_rect) == FALSE)
    {
        return std::nullopt;
    }
    return rect_from_win32(window_rect);
}

std::int64_t rect_center_x(core::Rect rectangle) noexcept
{
    return static_cast<std::int64_t>(rectangle.x())
         + (static_cast<std::int64_t>(rectangle.width()) / 2);
}

std::int64_t rect_center_y(core::Rect rectangle) noexcept
{
    return static_cast<std::int64_t>(rectangle.y())
         + (static_cast<std::int64_t>(rectangle.height()) / 2);
}

std::int64_t absolute_difference(std::int64_t left, std::int64_t right) noexcept
{
    return left >= right ? left - right : right - left;
}

core::Point cursor_position() noexcept
{
    POINT cursor{};
    if(GetCursorPos(&cursor) == FALSE)
    {
        return {};
    }
    return core::Point{
        .x = static_cast<int>(cursor.x),
        .y = static_cast<int>(cursor.y),
    };
}

} // namespace yucca::win32::detail
