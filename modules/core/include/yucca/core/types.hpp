#pragma once

#include <compare>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace yucca::core
{
namespace detail
{

[[nodiscard]] constexpr int clamp_to_int(std::int64_t value) noexcept
{
    if(value > std::numeric_limits<int>::max())
    {
        return std::numeric_limits<int>::max();
    }
    if(value < std::numeric_limits<int>::min())
    {
        return std::numeric_limits<int>::min();
    }
    return static_cast<int>(value);
}

} // namespace detail

/// Stable process-local identifier for a managed window.
class WindowId final
{
public:
    constexpr WindowId() noexcept = default;
    explicit constexpr WindowId(std::uint64_t value) noexcept : m_value{value} {}

    [[nodiscard]] constexpr std::uint64_t value() const noexcept
    {
        return m_value;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return m_value != 0;
    }

    [[nodiscard]] friend constexpr auto operator<=>(const WindowId&, const WindowId&) = default;

private:
    std::uint64_t m_value{};
};

/// Stable process-local identifier for a physical or virtual output.
class MonitorId final
{
public:
    constexpr MonitorId() noexcept = default;
    explicit constexpr MonitorId(std::uint64_t value) noexcept : m_value{value} {}

    [[nodiscard]] constexpr std::uint64_t value() const noexcept
    {
        return m_value;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return m_value != 0;
    }

    [[nodiscard]] friend constexpr auto operator<=>(const MonitorId&, const MonitorId&) = default;

private:
    std::uint64_t m_value{};
};

/// Stable process-local identifier for a node inside the layout tree.
///
/// The layout engine allocates a fresh, monotonically increasing id every
/// time a workspace or container is materialized. Ids are never reused so
/// external consumers (IPC subscribers, snapshot serializers, marks store)
/// can reference a node across the engine's lifetime without ambiguity. A
/// default-constructed `NodeId` represents "no node" and contextually
/// matches `std::optional<NodeId>{}`.
class NodeId final
{
public:
    constexpr NodeId() noexcept = default;
    explicit constexpr NodeId(std::uint64_t value) noexcept : m_value{value} {}

    [[nodiscard]] constexpr std::uint64_t value() const noexcept
    {
        return m_value;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept
    {
        return m_value != 0;
    }

    [[nodiscard]] friend constexpr auto operator<=>(const NodeId&, const NodeId&) = default;

private:
    std::uint64_t m_value{};
};

/// Pixel rectangle in the effective monitor work area.
class Rect final
{
public:
    constexpr Rect() noexcept = default;
    constexpr Rect(int x, int y, int width, int height) noexcept :
        m_x{x}, m_y{y}, m_width{width}, m_height{height}
    {
    }

    [[nodiscard]] constexpr int x() const noexcept
    {
        return m_x;
    }

    [[nodiscard]] constexpr int y() const noexcept
    {
        return m_y;
    }

    [[nodiscard]] constexpr int width() const noexcept
    {
        return m_width;
    }

    [[nodiscard]] constexpr int height() const noexcept
    {
        return m_height;
    }

    [[nodiscard]] constexpr int& x() noexcept
    {
        return m_x;
    }

    [[nodiscard]] constexpr int& y() noexcept
    {
        return m_y;
    }

    [[nodiscard]] constexpr int& width() noexcept
    {
        return m_width;
    }

    [[nodiscard]] constexpr int& height() noexcept
    {
        return m_height;
    }

    [[nodiscard]] constexpr bool is_valid() const noexcept
    {
        return m_width > 0 && m_height > 0;
    }

    [[nodiscard]] constexpr int right() const noexcept
    {
        return detail::clamp_to_int(
            static_cast<std::int64_t>(m_x) + static_cast<std::int64_t>(m_width)
        );
    }

    [[nodiscard]] constexpr int bottom() const noexcept
    {
        return detail::clamp_to_int(
            static_cast<std::int64_t>(m_y) + static_cast<std::int64_t>(m_height)
        );
    }

    [[nodiscard]] friend constexpr auto operator<=>(const Rect&, const Rect&) = default;

private:
    int m_x{};
    int m_y{};
    int m_width{};
    int m_height{};
};

/// Pixel point in the effective monitor work area.
struct Point final
{
    int x{};
    int y{};

    [[nodiscard]] friend constexpr auto operator<=>(const Point&, const Point&) = default;
};

/// Direction used by focus and movement commands.
enum class Direction : std::uint8_t
{
    left,
    right,
    up,
    down,
};

/// Split axis used by the tiling layout tree.
enum class Axis : std::uint8_t
{
    horizontal,
    vertical,
};

/// Container layout used by the `layout` and `split` commands.
/// Container layout used by the `layout` and `split` commands.
///
/// `splith` and `splitv` are direct equivalents of `Axis::horizontal` and
/// `Axis::vertical`; `tabbed` and `stacked` are i3/Sway-compatible layouts
/// that the parser accepts and the engine plumbing carries forward. The
/// reduced one-visible-child semantics for `tabbed` and `stacked` land in a
/// later commit; until then they dispatch as their axis equivalent so
/// existing splith/splitv behavior is preserved.
enum class ContainerLayout : std::uint8_t
{
    splith,
    splitv,
    tabbed,
    stacked,
};

/// Fullscreen scope for a managed window.
///
/// `none` is the default (regular tiled / floating state); `workspace`
/// covers the workspace's tiling area only (siblings hidden but other
/// workspaces unaffected); `global` covers the entire engine work area
/// across workspace switches. Only one window across the engine may be
/// in `global` mode at a time; only one per workspace in `workspace`.
enum class FullscreenMode : std::uint8_t
{
    none,
    workspace,
    global,
};

/// Returns the axis that `layout` currently dispatches against. Tabbed maps
/// to horizontal and stacked maps to vertical so the underlying split
/// computation stays unchanged until the dedicated tabbed/stacked rendering
/// lands.
[[nodiscard]] constexpr Axis axis_for_layout(ContainerLayout layout) noexcept
{
    switch(layout)
    {
        case ContainerLayout::splith:
        case ContainerLayout::tabbed:
            return Axis::horizontal;
        case ContainerLayout::splitv:
        case ContainerLayout::stacked:
            return Axis::vertical;
    }
    return Axis::horizontal;
}

/// Returns the canonical `ContainerLayout` for `axis`, useful when a caller
/// still works with `Axis` internally but needs to produce a layout value
/// (e.g., to seed a new container).
[[nodiscard]] constexpr ContainerLayout layout_for_axis(Axis axis) noexcept
{
    return axis == Axis::horizontal ? ContainerLayout::splith : ContainerLayout::splitv;
}

/// Per-window/per-engine border style, mirroring the Sway/i3 directive
/// `default_border <normal|none|pixel> [width]` and the runtime
/// `border <mode> [width]` command.
///
/// - `normal` keeps the native Win32 title bar / caption / sizing frame
///   untouched. Closest to the default Windows look.
/// - `none` strips the title bar and resizable frame; no border is
///   drawn. The user manages focus through Yucca's hotkeys.
/// - `pixel` strips the title bar and resizable frame and indicates the
///   tile boundary via a thin colored border whose thickness is
///   `border_width`. The exact rendering is backend-defined; today the
///   Win32 backend reuses the focus overlay at the requested width.
enum class BorderStyle : std::uint8_t
{
    normal,
    none,
    pixel,
};

/// 24-bit RGB color expressed as three 8-bit channels. Yucca stores
/// colors in this platform-neutral form so the layout engine and config
/// stay free of Win32 `COLORREF` types; backends translate at the edge
/// (the Win32 backend builds `RGB(r, g, b)` macros from these triples
/// when constructing GDI brushes).
struct Color final
{
    std::uint8_t red{};
    std::uint8_t green{};
    std::uint8_t blue{};

    [[nodiscard]] friend constexpr auto operator<=>(const Color&, const Color&) = default;
};

/// Requested visibility and geometry for one window in a placement snapshot.
struct Placement final
{
    WindowId window;
    Rect rectangle;
    bool visible{true};
    bool focused{false};
    bool minimized{false};
    /// Effective border style for this window in this placement. The
    /// engine resolves this from the per-window override (if set by
    /// `for_window [...] border ...` or a runtime `border` command),
    /// falling back to the engine's `LayoutOptions::border_style`.
    BorderStyle border_style{BorderStyle::normal};
    /// Effective border width when `border_style == pixel`. Ignored for
    /// `normal` and `none`. Carries the resolved value (per-window
    /// override or engine default) so the backend does not need access
    /// to `LayoutOptions`.
    int border_width{0};
    /// True when `border_style` came from an explicit per-window style
    /// override (a `for_window [...] border ...` rule or a runtime
    /// `border` command targeted at this window). Backends consult
    /// this when deciding whether to apply heuristic protections such
    /// as "skip chrome stripping for apps that paint their own
    /// chrome": user-explicit overrides bypass those heuristics so the
    /// user always gets what they asked for. A width-only override
    /// (style unchanged) does NOT set this flag.
    bool border_overridden{false};
    /// True when this placement represents the engine's view of the
    /// window being in any `FullscreenMode` (workspace or global) for
    /// the current snapshot. The Win32 backend keys its permanent
    /// external-fullscreen acceptance-block off this signal: when a
    /// window transitions from `fullscreen=true` to `fullscreen=false`
    /// across two consecutive applied placements the user has
    /// explicitly exited fullscreen (`$mod+f`, chrome restore button,
    /// or any other engine-driven exit) and we block the snap-back
    /// acceptance counter from re-arming fullscreen for that window
    /// for the rest of its lifetime. Geometry alone cannot
    /// disambiguate this transition because a single-tile workspace's
    /// tile rect equals the workspace-fullscreen rect.
    bool fullscreen{false};
    /// Optional indicator describing the tab/stack chrome strip the
    /// Win32 backend should draw above the focused window. Set only
    /// for the visible (active) child of a `tabbed` or `stacked`
    /// container -- siblings hide entirely so no per-sibling
    /// indicator is needed. The `rectangle` is the strip's screen-
    /// space rect (matches the chrome reservation inside
    /// `append_tiled_placements`); `count` and `active_index`
    /// together let the backend split the strip into N equal
    /// segments and highlight the active one. `tab_window_ids`
    /// carries one `WindowId` per segment in display order (the
    /// first visible tiled leaf of each child container, or zero
    /// when the child has no visible leaf) so the backend can look
    /// up each tab's title from its own live Win32 cache and render
    /// it in the segment. Keeping titles out of the engine
    /// preserves the core/Win32 separation: the engine knows which
    /// windows are stacked, the backend owns the strings. When the
    /// placement is not the active child of a collapsed container
    /// this is `std::nullopt`, and the backend hides the strip.
    struct TabBarInfo final
    {
        Rect rectangle;
        std::uint16_t count{0};
        std::uint16_t active_index{0};
        ContainerLayout layout{ContainerLayout::tabbed};
        std::vector<WindowId> tab_window_ids;

        [[nodiscard]] friend constexpr auto operator<=>(const TabBarInfo&, const TabBarInfo&) =
            default;
    };
    std::optional<TabBarInfo> tab_bar;

    [[nodiscard]] friend constexpr auto operator<=>(const Placement&, const Placement&) = default;
};

/// Layout spacing options derived from Sway/i3-like config directives.
struct LayoutOptions final
{
    int inner_gap{};
    int outer_gap{};
    /// Engine-wide default border width in pixels. Used when
    /// `border_style == pixel` and the per-window override is unset.
    int border_width{};
    /// Engine-wide default border style. Used when the per-window
    /// override is unset. `normal` keeps native Win32 chrome on every
    /// managed window; `none`/`pixel` strip it across the engine.
    BorderStyle border_style{BorderStyle::normal};
    /// Color of the focus border Yucca paints around the currently
    /// focused tile (the rectangle the Win32 backend renders via the
    /// focus overlay strips). Defaults to red for backward
    /// compatibility with pre-`client.focused` configs. Sway/i3's
    /// `client.focused <border> <bg> <text> <indicator> [<child_border>]`
    /// directive maps onto this single field: Yucca only renders the
    /// focus rectangle (Sway/i3's `child_border` color), so the parser
    /// pulls `child_border` when present and falls back to `border`
    /// otherwise. The other three Sway/i3 colors (background, text,
    /// indicator) have no corresponding render target in Yucca and
    /// are warned-but-accepted by the config parser.
    Color focused_border_color{.red = 255, .green = 0, .blue = 0};
    /// Minimum size enforced on floating windows. Zero means "no
    /// minimum"; positive values are pixels per axis. Yucca accepts
    /// the corresponding Sway/i3 directives for config compatibility and
    /// stores them here as clamp targets for any future floating
    /// backend. Strict tiling leaves floating windows untouched, so
    /// the values are advisory today.
    int floating_minimum_width{};
    int floating_minimum_height{};
    /// Maximum size enforced on floating windows. Zero means "no
    /// maximum"; positive values are pixels per axis.
    int floating_maximum_width{};
    int floating_maximum_height{};

    [[nodiscard]] friend constexpr auto operator<=>(const LayoutOptions&, const LayoutOptions&) =
        default;
};

} // namespace yucca::core
