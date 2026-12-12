#pragma once

/// @file
/// Owns the chrome-strip overlay Yucca paints above a tabbed or
/// stacked container's active child so the user can SEE that they are
/// inside a collapsed container (and how many siblings exist) without
/// having to memorise the workspace's tree layout. The overlay is
/// click-aware: a left click on a tab segment is hit-tested back to
/// the corresponding `WindowId` and dispatched through the focus
/// callback the backend installs, so users can switch tabs with the
/// mouse the way they would in a browser. The strip is a no-activate,
/// topmost window positioned at the bottom of the topmost band so it
/// stays above managed tiled windows while genuine topmost app overlays
/// remain above it; painted via `WM_PAINT`, with the rectangle, segment
/// count, and active index coming from `core::Placement::TabBarInfo`
/// populated by the engine. Hidden (zero-sized) when the active
/// window is not inside a collapsed container, so cost is zero in the
/// steady tile layout case.

#include "yucca/core/types.hpp"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <windows.h>

namespace yucca::win32::detail
{

class TabBarOverlay final
{
public:
    /// Callback installed by the backend: invoked from the overlay's
    /// WNDPROC on a left click that hit-tests onto a tab segment,
    /// carrying the `WindowId` of the clicked tab. The implementation
    /// is expected to enqueue a `core::WindowFocusedEvent` onto the
    /// backend event queue and wake the main thread so the engine
    /// re-resolves focus on the next pump tick.
    using FocusCallback = std::function<void(core::WindowId)>;

    TabBarOverlay() noexcept = default;

    /// Registers the tab-bar window class (idempotent across reloads)
    /// and constructs the strip window. Throws `std::runtime_error`
    /// on class registration or window creation failure -- both fatal
    /// because the indicator is the user's only cue when inside a
    /// collapsed container.
    [[nodiscard]] static TabBarOverlay create();

    TabBarOverlay(const TabBarOverlay&) = delete;
    TabBarOverlay& operator=(const TabBarOverlay&) = delete;

    TabBarOverlay(TabBarOverlay&& other) noexcept;
    TabBarOverlay& operator=(TabBarOverlay&& other) noexcept;

    ~TabBarOverlay();

    /// Returns `true` if `window` is the overlay's strip window. Window
    /// enumeration uses this to skip the overlay so it never gets
    /// classified as a managed window.
    [[nodiscard]] bool is(HWND window) const noexcept;

    /// Updates the focus and idle colours and invalidates the strip so
    /// it repaints on the next pump tick. No-op when both colours match
    /// the currently active ones (cheap to call on every layout apply).
    void set_colors(core::Color focus, core::Color idle) noexcept;

    /// Installs the click-to-focus callback. Pass `{}` to clear it
    /// (clicks then become no-ops). Safe to call before or after
    /// `show`.
    void set_focus_callback(FocusCallback callback) noexcept;

    /// Positions the strip over `info.rectangle` and makes it visible
    /// with `info.count` equal-width segments, highlighting the one at
    /// `info.active_index`. `tab_windows` carries one `HWND` per
    /// segment in the same order as `info.tab_window_ids` (resolved
    /// by the backend's `WindowId → HWND` map; `nullptr` for missing
    /// entries) so the overlay's `WM_PAINT` can call `GetWindowTextW`
    /// directly and render each tab's title inside its segment with
    /// ellipsis truncation. Stacked layouts get horizontal stripes
    /// instead of vertical (a faithful visual analogue of how the
    /// stack is rendered); tabbed layouts get vertical stripes.
    /// Invalid rects (zero or negative size) hide the overlay
    /// instead.
    void show(const core::Placement::TabBarInfo& info, std::span<const HWND> tab_windows) noexcept;

    /// Hides the strip without destroying it.
    void hide() noexcept;

    /// Explicitly destroys the strip window. Idempotent.
    void reset() noexcept;

private:
    static LRESULT CALLBACK
    window_proc(HWND window, UINT message, WPARAM word_param, LPARAM long_param);
    void paint(HWND window, HDC dc_handle) const noexcept;
    /// Caches the GDI font used to draw tab titles. The font is
    /// created lazily on first paint so the overlay's construction
    /// path stays cheap, then reused for the lifetime of the strip.
    [[nodiscard]] HFONT title_font() const noexcept;
    /// Returns the tab segment index covering client-space pixel
    /// `(x, y)`, or `std::nullopt` when the point falls into an
    /// inter-segment gap or outside the strip's painted area. Layout
    /// math mirrors `paint()` so hit-testing and rendering agree.
    [[nodiscard]] std::optional<std::size_t> hit_test(int x, int y) const noexcept;
    void dispatch_click(int x, int y) const noexcept;

    HWND m_window{};
    core::Color m_focus_color{.red = 255, .green = 0, .blue = 0};
    core::Color m_idle_color{.red = 64, .green = 64, .blue = 64};
    core::Placement::TabBarInfo m_info{};
    std::vector<HWND> m_tab_windows;
    FocusCallback m_focus_callback;
    mutable HFONT m_title_font{};
    bool m_has_info{false};
};

} // namespace yucca::win32::detail
