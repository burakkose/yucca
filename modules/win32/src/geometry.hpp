#pragma once

/// @file
/// Geometry and window-metadata helpers that translate between core's
/// pixel-space `Rect`/`Point` and Win32's `RECT`/`POINT`, query DWM frame
/// bounds, and read text/class/process identification off an `HWND`. Pure
/// functions; no state.

#include "yucca/core/types.hpp"

#include <cstdint>
#include <optional>
#include <string>

#include <windows.h>

namespace yucca::win32::detail
{

/// Builds a `core::Rect` from a Win32 `RECT`. Treats `rect.left`/`rect.top`
/// as origin and `right-left`/`bottom-top` as size; the caller is
/// responsible for ensuring the source rect is normalized.
[[nodiscard]] core::Rect rect_from_win32(const RECT& rect) noexcept;

/// Builds a Win32 `RECT` from a `core::Rect`. Loss-free as long as the
/// `core::Rect` fits in `LONG` (always true for monitor-space rects).
[[nodiscard]] RECT rect_to_win32(const core::Rect& rect) noexcept;

/// Reads a window's title bar text as UTF-8. Returns empty string on any
/// failure (including unknown HWNDs) -- the backend never blocks on
/// missing window text.
[[nodiscard]] std::string window_text(HWND window);

/// Reads a window's class name as UTF-8. Used for window classification.
[[nodiscard]] std::string class_name(HWND window);

/// Reads the executable name (basename only) of the process that owns
/// `window`. Used for window classification (per-app rules, etc.). Empty
/// string on failure.
[[nodiscard]] std::string process_name(HWND window);

/// Returns `true` when DWM reports the window as cloaked (hidden from
/// composition without being minimized -- typical of virtual-desktop
/// inactivity, suspended UWP apps, etc.). Used by enumeration to skip
/// windows that shouldn't be managed even though they technically exist.
[[nodiscard]] bool is_cloaked(HWND window) noexcept;

/// Returns the DWM extended frame bounds for `window`, which excludes the
/// invisible drop-shadow margin Windows pads around modern frames. This
/// is the rectangle to use for tiling math; the raw `GetWindowRect` value
/// includes the shadow and would leave visible gaps between tiles.
[[nodiscard]] std::optional<RECT> extended_frame_bounds(HWND window) noexcept;

/// Returns the visible-frame rect for `window`, preferring DWM's
/// extended bounds and falling back to `GetWindowRect`. Used wherever
/// the backend needs the *actual* on-screen footprint of a window.
[[nodiscard]] std::optional<core::Rect> visible_frame_rect(HWND window) noexcept;

/// X-axis center of a rectangle. Promotes to `int64` so chained arithmetic
/// against work-area coordinates never overflows on multi-monitor sums.
[[nodiscard]] std::int64_t rect_center_x(core::Rect rectangle) noexcept;

/// Y-axis center counterpart of `rect_center_x`.
[[nodiscard]] std::int64_t rect_center_y(core::Rect rectangle) noexcept;

/// Unsigned distance between two scalar coordinates. Used by drop-target
/// math which needs absolute distances for both axes.
[[nodiscard]] std::int64_t absolute_difference(std::int64_t left, std::int64_t right) noexcept;

/// Returns the current mouse cursor position in monitor coordinates, or
/// the origin (`{0,0}`) on `GetCursorPos` failure -- typical when no
/// physical mouse is attached.
[[nodiscard]] core::Point cursor_position() noexcept;

} // namespace yucca::win32::detail
