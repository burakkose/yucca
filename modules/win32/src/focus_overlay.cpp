#include "focus_overlay.hpp"

#include "yucca/core/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>

#include "string_utils.hpp"
#include <errhandlingapi.h>
#include <libloaderapi.h>
#include <minwindef.h>
#include <windef.h>
#include <windows.h>
#include <winerror.h>
#include <wingdi.h>
#include <winnt.h>

namespace yucca::win32::detail
{

namespace
{

constexpr auto focus_border_window_class = L"yucca.focus.border.window";
constexpr int focus_border_default_width = 2;
constexpr core::Color focus_border_default_color{.red = 255, .green = 0, .blue = 0};

[[nodiscard]] constexpr COLORREF to_colorref(core::Color color) noexcept
{
    return RGB(color.red, color.green, color.blue);
}

[[nodiscard]] HBRUSH make_focus_border_brush(core::Color color)
{
    auto* const brush = CreateSolidBrush(to_colorref(color));
    if(brush == nullptr)
    {
        throw std::runtime_error{last_error_message("failed to create focus border brush")};
    }
    return brush;
}

} // namespace

FocusBorderOverlay FocusBorderOverlay::create()
{
    // Window class registers with the default red brush so a strip
    // created before `set_color` paints with it. Later color changes
    // re-point the class background via `SetClassLongPtrW` and free
    // the prior brush from the overlay's `m_brush` slot. The brush
    // here is never freed by the overlay (the class owns it; process
    // exit cleans up).
    //
    // `hCursor` is the standard arrow even though strips are
    // click-through (`WS_EX_TRANSPARENT`): a null cursor lets Windows
    // occasionally show the IDC_APPSTARTING spinner as the mouse
    // crosses the strip, which the user reads as "the WM is loading
    // something". `MAKEINTRESOURCEW(32512)` is the numeric form of
    // `IDC_ARROW` (the `IDC_*` macros resolve to `LPSTR` unless the
    // TU is compiled with `UNICODE`).
    WNDCLASSEXW const window_class{
        .cbSize = sizeof(WNDCLASSEXW),
        .style = 0,
        .lpfnWndProc = DefWindowProcW,
        .cbClsExtra = 0,
        .cbWndExtra = 0,
        .hInstance = GetModuleHandleW(nullptr),
        .hIcon = nullptr,
        .hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)),
        .hbrBackground = make_focus_border_brush(focus_border_default_color),
        .lpszMenuName = nullptr,
        .lpszClassName = focus_border_window_class,
        .hIconSm = nullptr,
    };

    SetLastError(ERROR_SUCCESS);
    const ATOM registered = RegisterClassExW(&window_class);
    if(registered == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        // Class registration failed, so we own the brush we just
        // allocated -- free it to avoid a GDI leak before propagating
        // the error.
        DeleteObject(window_class.hbrBackground);
        throw std::runtime_error{last_error_message("failed to register focus border class")};
    }
    if(registered == 0)
    {
        // Class already registered (subsequent overlay create after a
        // reload): the previous registration owns its brush; ours is
        // unused.
        DeleteObject(window_class.hbrBackground);
    }

    FocusBorderOverlay overlay;
    overlay.m_color = focus_border_default_color;
    for(auto& window : overlay.m_windows)
    {
        window = CreateWindowExW(
            WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_TRANSPARENT,
            focus_border_window_class,
            L"",
            WS_POPUP,
            0,
            0,
            0,
            0,
            nullptr,
            nullptr,
            GetModuleHandleW(nullptr),
            nullptr
        );
        if(window == nullptr)
        {
            throw std::runtime_error{last_error_message("failed to create focus border window")};
        }
    }
    return overlay;
}

FocusBorderOverlay::FocusBorderOverlay(FocusBorderOverlay&& other) noexcept :
    m_windows{other.m_windows}, m_brush{other.m_brush}, m_color{other.m_color}
{
    other.m_windows.fill(nullptr);
    other.m_brush = nullptr;
}

FocusBorderOverlay& FocusBorderOverlay::operator=(FocusBorderOverlay&& other) noexcept
{
    if(this != &other)
    {
        reset();
        m_windows = other.m_windows;
        m_brush = other.m_brush;
        m_color = other.m_color;
        other.m_windows.fill(nullptr);
        other.m_brush = nullptr;
    }
    return *this;
}

FocusBorderOverlay::~FocusBorderOverlay()
{
    reset();
}

bool FocusBorderOverlay::is(HWND window) const noexcept
{
    return std::ranges::find(m_windows, window) != m_windows.end();
}

void FocusBorderOverlay::set_color(core::Color color)
{
    if(color == m_color && (m_brush != nullptr || m_windows.front() == nullptr))
    {
        // No color change AND either we already own a brush at this
        // color, or the overlay has been reset (nothing to update).
        return;
    }

    HBRUSH new_brush = make_focus_border_brush(color);
    HBRUSH previous_brush = m_brush;
    m_brush = new_brush;
    m_color = color;

    // Point the class background brush at the new brush so DefWindowProc's
    // WM_ERASEBKGND uses it on the next paint. SetClassLongPtrW returns
    // the previous class brush -- we DON'T delete it because the class
    // owns the originally-registered default red brush (which has the
    // same lifetime as the process), and on subsequent calls returns
    // the brush we set last time (which we tracked in `previous_brush`
    // and delete below).
    if(m_windows.front() != nullptr)
    {
        SetLastError(ERROR_SUCCESS);
        static_cast<void>(SetClassLongPtrW(
            m_windows.front(),
            GCLP_HBRBACKGROUND,
            reinterpret_cast<LONG_PTR>(new_brush)
        ));
        for(auto* const window : m_windows)
        {
            if(window != nullptr)
            {
                static_cast<void>(InvalidateRect(window, nullptr, TRUE));
            }
        }
    }

    if(previous_brush != nullptr)
    {
        DeleteObject(previous_brush);
    }
}

void FocusBorderOverlay::show(core::Rect rectangle, int width_pixels) noexcept
{
    if(!rectangle.is_valid())
    {
        hide();
        return;
    }

    const int requested = width_pixels > 0 ? width_pixels : focus_border_default_width;
    const int border =
        std::min(requested, std::max(1, std::min(rectangle.width(), rectangle.height())));
    const int side_height = std::max(0, rectangle.height() - (border * 2));
    const std::array rects{
        core::Rect{
            rectangle.x(),
            rectangle.y(),
            rectangle.width(),
            border,
        },
        core::Rect{
            rectangle.x(),
            rectangle.bottom() - border,
            rectangle.width(),
            border,
        },
        core::Rect{
            rectangle.x(),
            rectangle.y() + border,
            border,
            side_height,
        },
        core::Rect{
            rectangle.right() - border,
            rectangle.y() + border,
            border,
            side_height,
        },
    };

    for(std::size_t index = 0; index < m_windows.size(); ++index)
    {
        const auto& rect = rects[index];
        if(rect.width() <= 0 || rect.height() <= 0)
        {
            static_cast<void>(ShowWindow(m_windows[index], SW_HIDE));
            continue;
        }
        static_cast<void>(SetWindowPos(
            m_windows[index],
            HWND_TOPMOST,
            rect.x(),
            rect.y(),
            rect.width(),
            rect.height(),
            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW
        ));
    }
}

void FocusBorderOverlay::hide() noexcept
{
    for(auto* const window : m_windows)
    {
        if(window != nullptr)
        {
            static_cast<void>(ShowWindow(window, SW_HIDE));
        }
    }
}

void FocusBorderOverlay::reset() noexcept
{
    for(auto& window : m_windows)
    {
        if(window != nullptr)
        {
            DestroyWindow(window);
            window = nullptr;
        }
    }
    if(m_brush != nullptr)
    {
        DeleteObject(m_brush);
        m_brush = nullptr;
    }
    m_color = focus_border_default_color;
}

} // namespace yucca::win32::detail
