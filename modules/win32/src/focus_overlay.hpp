#pragma once

/// @file
/// Owns the focus-border overlay Yucca paints around the currently
/// focused tile. The overlay is composed of four top-most, click-through,
/// no-activate child windows (top, bottom, left, right strips) so the
/// outline is visible while ordinary keyboard/mouse input still reaches
/// the focused tile underneath. The class hides the GDI brush + window
/// class registration + per-edge `SetWindowPos` arithmetic; callers only
/// see `create()`, `set_color(color)`, `show(rect)`, `hide()`, and an
/// `is(HWND)` predicate used by enumeration to skip the overlay's own
/// windows. The brush color is configurable via Sway/i3's `client.focused`
/// directive (Yucca consumes the `child_border` color, falling back to
/// `border` when only four colors are given).

#include "yucca/core/types.hpp"

#include <array>

#include <windows.h>

namespace yucca::win32::detail
{

class FocusBorderOverlay final
{
public:
    FocusBorderOverlay() noexcept = default;

    /// Registers the focus-border window class (idempotent across
    /// reloads) and constructs the four strip windows. Throws
    /// `std::runtime_error` on class registration failure or window
    /// creation failure -- both are fatal for the daemon because the
    /// focus indicator is essential UX.
    [[nodiscard]] static FocusBorderOverlay create();

    FocusBorderOverlay(const FocusBorderOverlay&) = delete;
    FocusBorderOverlay& operator=(const FocusBorderOverlay&) = delete;

    FocusBorderOverlay(FocusBorderOverlay&& other) noexcept;
    FocusBorderOverlay& operator=(FocusBorderOverlay&& other) noexcept;

    ~FocusBorderOverlay();

    /// Returns `true` if `window` is one of the overlay's strip windows.
    /// Window enumeration uses this to skip the overlay so it never gets
    /// classified as a managed window.
    [[nodiscard]] bool is(HWND window) const noexcept;

    /// Recreates the GDI brush for `color` and invalidates the four
    /// strips so they repaint on the next message pump tick. No-op when
    /// `color` equals the currently active color (cheap to call on
    /// every layout apply). The strip window class background brush is
    /// updated via `SetClassLongPtrW(GCLP_HBRBACKGROUND)` so DefWindowProc's
    /// `WM_ERASEBKGND` handler picks up the new color without changing
    /// the strip windows' message loop. Throws `std::runtime_error`
    /// only if the new brush cannot be allocated; the overlay keeps the
    /// previous brush in that case so the focus indicator stays visible.
    void set_color(core::Color color);

    /// Positions the four strips around `rectangle` and makes them
    /// visible. Invalid rects (zero/negative width or height) hide the
    /// overlay instead -- safer than positioning a zero-sized window.
    /// `width_pixels` controls how thick each edge strip is; values <=
    /// 0 fall back to the historical 2 px default so callers that
    /// haven't been updated continue to draw the standard focus
    /// indicator.
    void show(core::Rect rectangle, int width_pixels = 0) noexcept;

    /// Hides all four strips without destroying them.
    void hide() noexcept;

    /// Explicitly destroys the strip windows. Idempotent.
    void reset() noexcept;

private:
    std::array<HWND, 4> m_windows{};
    /// Currently active GDI brush. Owned by the overlay -- destroyed
    /// in `reset()` (and at move) -- and never shared with any other
    /// process or thread. Held as `HBRUSH` rather than the local
    /// `GdiBrush` RAII type because the implementation .cpp owns that
    /// type as TU-local; the header carries only the bare handle.
    HBRUSH m_brush{};
    core::Color m_color{.red = 255, .green = 0, .blue = 0};
};

} // namespace yucca::win32::detail
