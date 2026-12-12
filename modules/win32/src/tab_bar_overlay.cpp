#include "tab_bar_overlay.hpp"

#include "yucca/core/types.hpp"
#include "yucca/platform/logging.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include "string_utils.hpp"
#include <dwmapi.h>
#include <errhandlingapi.h>
#include <libloaderapi.h>
#include <minwindef.h>
#include <windef.h>
#include <windows.h>
#include <windowsx.h>
#include <winerror.h>
#include <wingdi.h>
#include <winnt.h>
#include <winreg.h>

namespace yucca::win32::detail
{

namespace
{

constexpr auto tab_bar_window_class = L"yucca.tab.bar.overlay.window";
constexpr int tab_bar_segment_gap_px = 2;
constexpr int tab_bar_segment_min_width_px = 4;
/// Point size for the tab title font. Scaled to the bar's monitor DPI
/// before `CreateFontIndirectW` so 13 pt renders the same physical
/// height on 96-DPI desktops and 200-DPI Surface displays.
constexpr int tab_bar_font_point_size = 13;
/// Default colors used when the system-theme query fails. Mirror the
/// Windows 11 dark / light titlebar palette so the overlay never
/// looks foreign even when DWM colorization is unreadable.
constexpr core::Color tab_bar_default_dark_idle{
    .red = 32,
    .green = 32,
    .blue = 32,
};
constexpr core::Color tab_bar_default_dark_idle_text{
    .red = 200,
    .green = 200,
    .blue = 200,
};
constexpr core::Color tab_bar_default_light_idle{
    .red = 243,
    .green = 243,
    .blue = 243,
};
constexpr core::Color tab_bar_default_light_idle_text{
    .red = 64,
    .green = 64,
    .blue = 64,
};
constexpr core::Color tab_bar_default_accent{
    .red = 0,
    .green = 120,
    .blue = 212,
};

[[nodiscard]] constexpr COLORREF to_colorref(core::Color color) noexcept
{
    return RGB(color.red, color.green, color.blue);
}

/// Reads the user's "apps use light theme" preference from the Windows
/// personalization registry key. Returns `true` when the user is on
/// dark mode (the registry key is named for the inverse, hence the
/// flip). Falls back to dark on read failure -- Windows 11's default
/// install ships dark, and dark looks correct on more monitors than
/// light when no preference can be read.
[[nodiscard]] bool system_uses_dark_theme() noexcept
{
    DWORD value = 0;
    DWORD value_size = sizeof(value);
    const auto status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &value_size
    );
    if(status != ERROR_SUCCESS)
    {
        return true;
    }
    return value == 0;
}

/// Returns the user's current DWM colorization color (the OS accent),
/// or `std::nullopt` when the API is unavailable (very old Windows or
/// DWM disabled). The DWORD layout from `DwmGetColorizationColor` is
/// `0xAARRGGBB`; we drop the alpha channel.
[[nodiscard]] std::optional<core::Color> system_accent_color() noexcept
{
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if(DwmGetColorizationColor(&argb, &opaque) != S_OK)
    {
        return std::nullopt;
    }
    return core::Color{
        .red = static_cast<std::uint8_t>((argb >> 16) & 0xFFU),
        .green = static_cast<std::uint8_t>((argb >> 8) & 0xFFU),
        .blue = static_cast<std::uint8_t>(argb & 0xFFU),
    };
}

/// Picks a text foreground that contrasts with `background` using the
/// standard sRGB luminance approximation. Skips the gamma round-trip --
/// at the tab strip's scale a perceptual model would not change the
/// outcome for any colour reachable from DWM colorization plus the
/// fallback palette above.
[[nodiscard]] constexpr core::Color contrasting_text(core::Color background) noexcept
{
    const auto luminance =
        ((static_cast<int>(background.red) * 299) + (static_cast<int>(background.green) * 587)
         + (static_cast<int>(background.blue) * 114))
        / 1000;
    constexpr int light_threshold = 140;
    if(luminance >= light_threshold)
    {
        return core::Color{.red = 16, .green = 16, .blue = 16};
    }
    return core::Color{.red = 240, .green = 240, .blue = 240};
}

struct ResolvedTheme final
{
    core::Color active_fill;
    core::Color active_text;
    core::Color idle_fill;
    core::Color idle_text;
};

/// Resolves the four colours used to paint the strip from the live
/// system theme. Called on every paint -- both queries (registry read
/// and `DwmGetColorizationColor`) cost well under a microsecond, and
/// the overlay only repaints when the engine changes the placement.
[[nodiscard]] ResolvedTheme resolve_theme() noexcept
{
    const bool dark = system_uses_dark_theme();
    const auto accent = system_accent_color().value_or(tab_bar_default_accent);
    const auto idle_fill = dark ? tab_bar_default_dark_idle : tab_bar_default_light_idle;
    const auto idle_text = dark ? tab_bar_default_dark_idle_text : tab_bar_default_light_idle_text;
    return ResolvedTheme{
        .active_fill = accent,
        .active_text = contrasting_text(accent),
        .idle_fill = idle_fill,
        .idle_text = idle_text,
    };
}

} // namespace

TabBarOverlay TabBarOverlay::create()
{
    WNDCLASSEXW const window_class{
        .cbSize = sizeof(WNDCLASSEXW),
        .style = 0,
        .lpfnWndProc = &TabBarOverlay::window_proc,
        .cbClsExtra = 0,
        .cbWndExtra = sizeof(LONG_PTR),
        .hInstance = GetModuleHandleW(nullptr),
        .hIcon = nullptr,
        // IDC_HAND (32649) signals the strip is clickable; users learn
        // they can switch tabs by clicking the same way they would in
        // a browser.
        .hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32649)),
        .hbrBackground = nullptr,
        .lpszMenuName = nullptr,
        .lpszClassName = tab_bar_window_class,
        .hIconSm = nullptr,
    };
    if(RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        throw std::runtime_error{last_error_message("failed to register tab bar overlay class")};
    }

    TabBarOverlay overlay;
    // WS_EX_NOACTIVATE keeps a tab click from stealing foreground
    // ownership away from the clicked tab's window; WS_EX_TOOLWINDOW
    // hides the strip from Alt-Tab and the taskbar; WS_EX_LAYERED
    // gives us the alpha channel for future translucency. We
    // deliberately do NOT set WS_EX_TRANSPARENT -- transparency would
    // make the WNDPROC swallow no input and the tab strip needs left
    // clicks to drive focus switches. Keep WS_EX_TOPMOST so managed
    // foreground windows and hidden stacked siblings (whose previous
    // rects may still extend into the strip) can never paint over it;
    // `show()` places the strip at the very bottom of the topmost band
    // so genuine topmost app overlays (such as Microsoft Teams'
    // "Sharing control bar" or Snipping Tool's capture bar) stay
    // visible and clickable above the tab/stack strip.
    overlay.m_window = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        tab_bar_window_class,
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
    if(overlay.m_window == nullptr)
    {
        throw std::runtime_error{last_error_message("failed to create tab bar overlay window")};
    }
    SetWindowLongPtrW(overlay.m_window, GWLP_USERDATA, std::bit_cast<LONG_PTR>(&overlay));
    SetLayeredWindowAttributes(overlay.m_window, 0, 255, LWA_ALPHA);
    return overlay;
}

TabBarOverlay::TabBarOverlay(TabBarOverlay&& other) noexcept :
    m_window{other.m_window}, m_focus_color{other.m_focus_color}, m_idle_color{other.m_idle_color},
    m_info{std::move(other.m_info)}, m_tab_windows{std::move(other.m_tab_windows)},
    m_focus_callback{std::move(other.m_focus_callback)}, m_title_font{other.m_title_font},
    m_has_info{other.m_has_info}
{
    other.m_window = nullptr;
    other.m_title_font = nullptr;
    other.m_has_info = false;
    if(m_window != nullptr)
    {
        SetWindowLongPtrW(m_window, GWLP_USERDATA, std::bit_cast<LONG_PTR>(this));
    }
}

TabBarOverlay& TabBarOverlay::operator=(TabBarOverlay&& other) noexcept
{
    if(this == &other)
    {
        return *this;
    }
    reset();
    m_window = other.m_window;
    m_focus_color = other.m_focus_color;
    m_idle_color = other.m_idle_color;
    m_info = std::move(other.m_info);
    m_tab_windows = std::move(other.m_tab_windows);
    m_focus_callback = std::move(other.m_focus_callback);
    m_title_font = other.m_title_font;
    m_has_info = other.m_has_info;
    other.m_window = nullptr;
    other.m_title_font = nullptr;
    other.m_has_info = false;
    if(m_window != nullptr)
    {
        SetWindowLongPtrW(m_window, GWLP_USERDATA, std::bit_cast<LONG_PTR>(this));
    }
    return *this;
}

TabBarOverlay::~TabBarOverlay()
{
    reset();
}

bool TabBarOverlay::is(HWND window) const noexcept
{
    return window != nullptr && window == m_window;
}

void TabBarOverlay::set_colors(core::Color focus, core::Color idle) noexcept
{
    if(focus == m_focus_color && idle == m_idle_color)
    {
        return;
    }
    m_focus_color = focus;
    m_idle_color = idle;
    if(m_window != nullptr && m_has_info)
    {
        InvalidateRect(m_window, nullptr, TRUE);
    }
}

void TabBarOverlay::show(
    const core::Placement::TabBarInfo& info,
    std::span<const HWND> tab_windows
) noexcept
{
    if(m_window == nullptr)
    {
        return;
    }
    if(info.rectangle.width() <= 0 || info.rectangle.height() <= 0 || info.count == 0)
    {
        hide();
        return;
    }
    try
    {
        m_info = info;
        m_tab_windows.assign(tab_windows.begin(), tab_windows.end());
        m_has_info = true;
    }
    catch(...)
    {
        // Allocation failure while caching the tab window list must not
        // propagate across the Win32 boundary. Keep the previous bar
        // contents and skip the resize/repaint so we do not show stale
        // titles against a fresh geometry.
        yucca::logging::log("tabbar", "show_state_alloc_failed");
        return;
    }
    // Position the strip at the bottom of the topmost band (after all other
    // WS_EX_TOPMOST windows): strictly above every managed non-topmost window
    // and hidden sibling, yet strictly below genuine topmost app overlays
    // (such as Microsoft Teams' `Sharing control bar`).
    constexpr UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING;
    constexpr int max_topmost_walk = 512;
    std::array<HWND, 16> tail_topmost{};
    std::size_t count = 0;
    int steps = 0;
    // NOLINTNEXTLINE(misc-misplaced-const) -- opaque HWND
    for(HWND cur = GetTopWindow(nullptr); cur != nullptr && steps < max_topmost_walk;
        cur = GetWindow(cur, GW_HWNDNEXT), ++steps)
    {
        const auto ex_style = static_cast<DWORD>(GetWindowLongPtrW(cur, GWL_EXSTYLE));
        if((ex_style & WS_EX_TOPMOST) == 0U)
        {
            break;
        }
        if(cur == m_window)
        {
            continue;
        }
        tail_topmost[count % tail_topmost.size()] = cur;
        ++count;
    }

    bool positioned = false;
    const std::size_t attempts = std::min(count, tail_topmost.size());
    for(std::size_t offset = 0; offset < attempts; ++offset)
    {
        const std::size_t slot = (count - 1U - offset) % tail_topmost.size();
        if(SetWindowPos(
               m_window,
               tail_topmost[slot],
               info.rectangle.x(),
               info.rectangle.y(),
               info.rectangle.width(),
               info.rectangle.height(),
               flags
           )
           != FALSE)
        {
            positioned = true;
            break;
        }
    }
    if(!positioned)
    {
        SetWindowPos(
            m_window,
            HWND_TOPMOST,
            info.rectangle.x(),
            info.rectangle.y(),
            info.rectangle.width(),
            info.rectangle.height(),
            flags
        );
    }
    // Paint the new active segment before returning to the actor loop.
    // Deferring WM_PAINT to the next pump tick lets a busy WinEvent queue
    // surface the target window while the old tab title remains highlighted.
    static_cast<void>(InvalidateRect(m_window, nullptr, FALSE));
    static_cast<void>(UpdateWindow(m_window));
}

void TabBarOverlay::hide() noexcept
{
    m_has_info = false;
    if(m_window != nullptr)
    {
        ShowWindow(m_window, SW_HIDE);
    }
}

void TabBarOverlay::reset() noexcept
{
    if(m_window != nullptr)
    {
        DestroyWindow(m_window);
        m_window = nullptr;
    }
    if(m_title_font != nullptr)
    {
        DeleteObject(m_title_font);
        m_title_font = nullptr;
    }
    m_tab_windows.clear();
    m_has_info = false;
}

void TabBarOverlay::set_focus_callback(FocusCallback callback) noexcept
{
    m_focus_callback = std::move(callback);
}

LRESULT CALLBACK
TabBarOverlay::window_proc(HWND window, UINT message, WPARAM word_param, LPARAM long_param)
{
    if(message == WM_PAINT)
    {
        auto* const self = std::bit_cast<TabBarOverlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        PAINTSTRUCT paint{};
        auto* const dc_handle = BeginPaint(window, &paint);
        if(self != nullptr && dc_handle != nullptr)
        {
            self->paint(window, dc_handle);
        }
        EndPaint(window, &paint);
        return 0;
    }
    if(message == WM_LBUTTONDOWN)
    {
        auto* const self = std::bit_cast<TabBarOverlay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if(self != nullptr)
        {
            const auto x = GET_X_LPARAM(long_param);
            const auto y = GET_Y_LPARAM(long_param);
            self->dispatch_click(x, y);
        }
        return 0;
    }
    if(message == WM_ERASEBKGND)
    {
        // We paint the entire surface in `WM_PAINT`; suppress the
        // default erase to avoid a one-frame flash of the
        // class-background brush (which we deliberately do not
        // configure) before the segments are drawn.
        return 1;
    }
    if(message == WM_MOUSEACTIVATE)
    {
        // Belt-and-suspenders next to `WS_EX_NOACTIVATE`: tell the
        // hit-test path explicitly NOT to give the strip foreground
        // ownership when clicked, so the clicked tab's window can be
        // brought to the front instead.
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(window, message, word_param, long_param);
}

std::optional<std::size_t> TabBarOverlay::hit_test(int x, int y) const noexcept
{
    if(!m_has_info || m_info.count == 0)
    {
        return std::nullopt;
    }
    RECT client{};
    if(GetClientRect(m_window, &client) == FALSE)
    {
        return std::nullopt;
    }
    if(x < client.left || x >= client.right || y < client.top || y >= client.bottom)
    {
        return std::nullopt;
    }
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if(width <= 0 || height <= 0)
    {
        return std::nullopt;
    }
    const bool stacked = m_info.layout == core::ContainerLayout::stacked;
    const int segments = m_info.count;
    const int gaps = (segments > 1) ? (segments - 1) * tab_bar_segment_gap_px : 0;

    if(stacked)
    {
        const int total_height = std::max(0, height - gaps);
        const int segment_height = std::max(tab_bar_segment_min_width_px, total_height / segments);
        const int local_y = y - client.top;
        const int stride = segment_height + tab_bar_segment_gap_px;
        const int index = local_y / stride;
        if(index < 0 || index >= segments)
        {
            return std::nullopt;
        }
        const int row_start = index * stride;
        if(local_y - row_start >= segment_height)
        {
            return std::nullopt;
        }
        return static_cast<std::size_t>(index);
    }

    const int total_width = std::max(0, width - gaps);
    const int segment_width = std::max(tab_bar_segment_min_width_px, total_width / segments);
    const int local_x = x - client.left;
    const int stride = segment_width + tab_bar_segment_gap_px;
    const int index = local_x / stride;
    if(index < 0 || index >= segments)
    {
        return std::nullopt;
    }
    const int col_start = index * stride;
    if(local_x - col_start >= segment_width)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(index);
}

void TabBarOverlay::dispatch_click(int x, int y) const noexcept
{
    if(!m_focus_callback)
    {
        return;
    }
    const auto index = hit_test(x, y);
    if(!index)
    {
        return;
    }
    if(*index >= m_info.tab_window_ids.size())
    {
        return;
    }
    const auto window_id = m_info.tab_window_ids[*index];
    if(window_id.value() == 0U)
    {
        return;
    }
    try
    {
        m_focus_callback(window_id);
    }
    catch(...)
    {
        // The focus callback hops back into the runtime; any failure
        // there must not unwind across the Win32 click handler.
        yucca::logging::log("tabbar", "dispatch_click_failed");
    }
}

HFONT TabBarOverlay::title_font() const noexcept
{
    if(m_title_font != nullptr)
    {
        return m_title_font;
    }
    // Query the system caption (title bar) font and use it verbatim so
    // Yucca's tab strip matches the user's Windows title bars across
    // themes, DPI, and accessibility text-size settings. Falls back to
    // a hand-built Segoe UI when the system call fails (rare; mostly
    // stripped-down server SKUs).
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    LOGFONTW logfont{};
    if(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0) != FALSE)
    {
        logfont = metrics.lfCaptionFont;
    }
    else
    {
        logfont.lfHeight = -MulDiv(tab_bar_font_point_size, 96, 72);
        logfont.lfWeight = FW_NORMAL;
        logfont.lfCharSet = DEFAULT_CHARSET;
        logfont.lfOutPrecision = OUT_DEFAULT_PRECIS;
        logfont.lfClipPrecision = CLIP_DEFAULT_PRECIS;
        logfont.lfQuality = CLEARTYPE_QUALITY;
        logfont.lfPitchAndFamily = DEFAULT_PITCH | FF_DONTCARE;
        constexpr std::array<wchar_t, 9>
            face{L'S', L'e', L'g', L'o', L'e', L' ', L'U', L'I', L'\0'};
        static_assert(face.size() <= sizeof(logfont.lfFaceName) / sizeof(wchar_t));
        std::ranges::copy(face, std::begin(logfont.lfFaceName));
    }
    m_title_font = CreateFontIndirectW(&logfont);
    return m_title_font;
}

void TabBarOverlay::paint(HWND window, HDC dc_handle) const noexcept
{
    try
    {
        if(!m_has_info || m_info.count == 0)
        {
            return;
        }
        RECT client{};
        if(GetClientRect(window, &client) == FALSE)
        {
            return;
        }
        const int width = client.right - client.left;
        const int height = client.bottom - client.top;
        if(width <= 0 || height <= 0)
        {
            return;
        }

        // Resolve the four paint colours from the live system theme on
        // every paint. Both queries (registry DWORD read for dark mode +
        // DwmGetColorizationColor for the accent) are well under a
        // microsecond, and the overlay only repaints when the engine
        // changes the placement -- cheaper than maintaining a side cache
        // we would also have to invalidate on WM_THEMECHANGED /
        // WM_DWMCOLORIZATIONCOLORCHANGED.
        const auto theme = resolve_theme();
        auto* const idle_brush = CreateSolidBrush(to_colorref(theme.idle_fill));
        auto* const focus_brush = CreateSolidBrush(to_colorref(theme.active_fill));
        if(idle_brush == nullptr || focus_brush == nullptr)
        {
            if(idle_brush != nullptr)
            {
                DeleteObject(idle_brush);
            }
            if(focus_brush != nullptr)
            {
                DeleteObject(focus_brush);
            }
            return;
        }
        FillRect(dc_handle, &client, idle_brush);

        // Establish text-rendering state once per paint: transparent
        // background so segment fills show through; the system caption
        // font; and a per-segment foreground colour that always contrasts
        // with its segment fill.
        HFONT font = title_font();
        HFONT previous_font =
            (font != nullptr) ? static_cast<HFONT>(SelectObject(dc_handle, font)) : nullptr;
        const int previous_bk_mode = SetBkMode(dc_handle, TRANSPARENT);

        constexpr int text_inset_px = 8;
        constexpr UINT text_format =
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | DT_LEFT;

        const auto draw_segment_label =
            [&](const RECT& segment, std::size_t tab_index, bool is_active)
        {
            if(tab_index >= m_tab_windows.size())
            {
                return;
            }
            HWND tab_window = m_tab_windows[tab_index];
            if(tab_window == nullptr)
            {
                return;
            }
            const int length = GetWindowTextLengthW(tab_window);
            if(length <= 0)
            {
                return;
            }
            std::wstring title(static_cast<std::size_t>(length), L'\0');
            const int copied = GetWindowTextW(tab_window, title.data(), length + 1);
            if(copied <= 0)
            {
                return;
            }
            title.resize(static_cast<std::size_t>(copied));
            RECT text_rect = segment;
            text_rect.left += text_inset_px;
            text_rect.right -= text_inset_px;
            if(text_rect.right <= text_rect.left)
            {
                return;
            }
            SetTextColor(dc_handle, to_colorref(is_active ? theme.active_text : theme.idle_text));
            DrawTextW(
                dc_handle,
                title.c_str(),
                static_cast<int>(title.size()),
                &text_rect,
                text_format
            );
        };

        const bool stacked = m_info.layout == core::ContainerLayout::stacked;
        const int segments = m_info.count;
        const int gaps = (segments > 1) ? (segments - 1) * tab_bar_segment_gap_px : 0;

        if(stacked)
        {
            // Stacked: horizontal stripes piled vertically. Every row
            // gets the full strip width which leaves room for the
            // window title; the active row paints in `focus_brush` and
            // the rest stay on the `idle_brush` background. Titles use
            // the contrasting colour so they read on either fill.
            const int total_height = std::max(0, height - gaps);
            const int segment_height =
                std::max(tab_bar_segment_min_width_px, total_height / segments);
            for(int index = 0; index < segments; ++index)
            {
                const int top = index * (segment_height + tab_bar_segment_gap_px);
                const RECT row{
                    .left = client.left,
                    .top = client.top + top,
                    .right = client.right,
                    .bottom = client.top + top + segment_height,
                };
                const bool is_active = static_cast<std::uint16_t>(index) == m_info.active_index;
                if(is_active)
                {
                    FillRect(dc_handle, &row, focus_brush);
                }
                draw_segment_label(row, static_cast<std::size_t>(index), is_active);
            }
        }
        else
        {
            // Tabbed: vertical segments side by side. Each tab gets an
            // equal share of the strip width; the active one fills with
            // focus colour, the rest sit on the idle background. Titles
            // ellipsize when the per-tab width cannot fit the full
            // text.
            const int total_width = std::max(0, width - gaps);
            const int segment_width =
                std::max(tab_bar_segment_min_width_px, total_width / segments);
            for(int index = 0; index < segments; ++index)
            {
                const int left = index * (segment_width + tab_bar_segment_gap_px);
                const RECT segment{
                    .left = client.left + left,
                    .top = client.top,
                    .right = client.left + left + segment_width,
                    .bottom = client.bottom,
                };
                const bool is_active = static_cast<std::uint16_t>(index) == m_info.active_index;
                if(is_active)
                {
                    FillRect(dc_handle, &segment, focus_brush);
                }
                draw_segment_label(segment, static_cast<std::size_t>(index), is_active);
            }
        }

        SetBkMode(dc_handle, previous_bk_mode);
        if(previous_font != nullptr)
        {
            SelectObject(dc_handle, previous_font);
        }
        DeleteObject(idle_brush);
        DeleteObject(focus_brush);
    }
    catch(...)
    {
        // Title-string allocation or DWM calls in the paint pipeline
        // must not unwind across WM_PAINT. The window will be repainted
        // on the next invalidation; drop this frame.
        yucca::logging::log("tabbar", "paint_failed");
    }
}

} // namespace yucca::win32::detail
