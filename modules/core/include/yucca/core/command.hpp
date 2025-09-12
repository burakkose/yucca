#pragma once

#include "yucca/core/error.hpp"
#include "yucca/core/types.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>

namespace yucca::core
{

/// Target accepted by focus commands beyond the four geometric directions.
enum class FocusTarget : std::uint8_t
{
    left,
    right,
    up,
    down,
    parent,
    child,
    next,
    previous,
};

/// Workspace selector accepted by Sway/i3-like workspace commands.
enum class WorkspaceSelector : std::uint8_t
{
    named,
    next,
    previous,
    back_and_forth,
};

/// Toggle mode accepted by boolean Sway/i3-like commands.
enum class ToggleMode : std::uint8_t
{
    toggle,
    enable,
    disable,
};

/// Resize operation requested by a keyboard resize command.
enum class ResizeAction : std::uint8_t
{
    grow,
    shrink,
    set,
};

/// Resize dimension requested by a keyboard resize command.
enum class ResizeDimension : std::uint8_t
{
    width,
    height,
};

/// Unit accepted by i3-style resize commands.
enum class ResizeUnit : std::uint8_t
{
    pixels,
    percentage_points,
};

/// How a `mark` command mutates a window's existing mark list.
///
/// * `add` appends the mark, leaving any other marks in place.
/// * `replace` removes every existing mark on the focused window first,
///   then applies the new one — matches Sway/i3's default `mark --replace`.
/// * `toggle` removes the mark when already present on the focused
///   window, otherwise adds it.
enum class MarkOperation : std::uint8_t
{
    add,
    replace,
    toggle,
};

/// Target form accepted by `move position`. `coordinates` carries the
/// explicit (x, y) values; `center` requests centering on the work
/// area; `mouse` (Sway/i3's pointer-warp) is hard-rejected by Yucca at
/// parse time because Windows blocks pointer warping under UIPI.
enum class MovePositionTarget : std::uint8_t
{
    coordinates,
    center,
};

/// Launches a process without blocking the WM actor.
struct ExecCommand final
{
    std::string command_line;
    bool always{false};
};

/// Reloads configuration while preserving the last valid config on failure.
struct ReloadCommand final
{
};

/// Requests a graceful WM shutdown.
struct ExitCommand final
{
};

/// Requests closing the currently focused window.
struct KillCommand final
{
};

/// Moves logical focus.
struct FocusCommand final
{
    FocusTarget target{FocusTarget::next};
};

/// Moves the focused container in the current workspace.
struct MoveCommand final
{
    Direction direction{Direction::right};
};

/// Moves the focused container to a workspace.
struct MoveContainerToWorkspaceCommand final
{
    std::string workspace_name;
};

/// Moves the focused workspace to an output target.
struct MoveWorkspaceToOutputCommand final
{
    std::string output_target;
};

/// Changes the insertion split axis.
struct SplitCommand final
{
    ContainerLayout layout{ContainerLayout::splith};
};

/// Changes the current layout mode.
struct LayoutCommand final
{
    ContainerLayout layout{ContainerLayout::splith};
};

/// Switches or navigates workspaces.
struct WorkspaceCommand final
{
    WorkspaceSelector selector{WorkspaceSelector::named};
    std::string name;
};

/// Changes fullscreen state for the focused window.
struct FullscreenCommand final
{
    ToggleMode mode{ToggleMode::toggle};
    /// Whether the fullscreen target is the window's workspace
    /// (default, Sway/i3 `fullscreen`) or the entire engine work area
    /// (Sway/i3 `fullscreen global`).
    FullscreenMode scope{FullscreenMode::workspace};
};

/// Changes floating state for the focused window.
struct FloatingCommand final
{
    ToggleMode mode{ToggleMode::toggle};
};

/// Resizes the focused container by logical layout units.
struct ResizeCommand final
{
    ResizeAction action{ResizeAction::grow};
    ResizeDimension dimension{ResizeDimension::width};
    ResizeUnit unit{ResizeUnit::pixels};
    int amount{};
};

/// Switches the active binding mode.
struct ModeCommand final
{
    std::string name;
};

/// Adds, replaces, or toggles a mark on the focused window.
///
/// Mark names are arbitrary user-provided strings. The same mark may live
/// on multiple windows simultaneously; the layout engine does not enforce
/// uniqueness. See `UnmarkCommand` for removal.
struct MarkCommand final
{
    std::string name;
    MarkOperation operation{MarkOperation::replace};
};

/// Removes marks from the focused window.
///
/// When `name` is empty, all marks on the focused window are cleared
/// (Sway/i3's bare `unmark`). When `name` is set, only that mark is removed
/// (Sway/i3's `unmark <name>`); other marks on the same window are preserved.
struct UnmarkCommand final
{
    std::string name;
};

/// Dumps a snapshot of the engine's current state (active workspace,
/// per-workspace window list with their key flags, focus pointers) to
/// the daemon's diagnostics stream. Triggered by `yuccactl tree` or by
/// a `bindsym ... tree` line, and intended as a "what does Yucca
/// think the world looks like" debug seam -- particularly useful for
/// hunting down leftover windows when the OS-side and Yucca-side
/// pictures disagree. Sway/i3 expose the same information via
/// `swaymsg -t get_tree` / `i3-msg -t get_tree`; Yucca's variant
/// is one-way to stderr because our IPC layer doesn't synchronously
/// round-trip arbitrary responses (only `ok`/`error: ...`).
struct TreeCommand final
{
};

/// Changes the border style of the focused window (runtime command) or
/// of windows matched by a `for_window` rule (insertion-time command).
///
/// Mirrors the Sway/i3 grammar:
///   - `border normal` / `border normal <N>` (N is the side-border
///     thickness around the native title bar; defaults to 2)
///   - `border none`
///   - `border pixel <N>` (N is the colored border width; default 2 if
///     omitted, matching Sway/i3's behaviour)
///
/// The width is meaningful only for the `pixel` style; the engine still
/// stores it for `normal` to preserve sway parity, but the value is
/// advisory there.
struct BorderCommand final
{
    BorderStyle style{BorderStyle::normal};
    int width{2};
};

/// Requests showing or hiding the per-window mark visualization.
///
/// Yucca accepts the command for config compatibility but currently
/// has no chrome layer to render marks. The command is recorded for the
/// future render path; the engine itself stores the toggle state so a
/// later commit can wire it into the chrome subsystem without changing
/// the public surface.
struct ShowMarksCommand final
{
    ToggleMode mode{ToggleMode::toggle};
};

/// Moves the focused floating window to an explicit position or to the
/// center of the work area.
///
/// Recognized by the parser for Sway/i3-config compatibility. Yucca's
/// strict-tiling runtime treats this as a no-op for tiled windows; the
/// future floating backend will honor it. The Sway/i3 `move position
/// mouse` form is hard-rejected at parse time because Windows under
/// UIPI does not reliably warp the cursor.
struct MovePositionCommand final
{
    MovePositionTarget target{MovePositionTarget::coordinates};
    int x{};
    int y{};
};

/// Toggles the visibility of the next window in the scratchpad pool.
///
/// Yucca does not implement a scratchpad under strict tiling; the
/// command is accepted for config compatibility and the runtime emits
/// a diagnostic when invoked. Parsing here is structural so existing
/// configs load.
struct ScratchpadShowCommand final
{
};

/// Moves the focused window into the scratchpad pool. Parse-and-no-op
/// for the same reasons as `ScratchpadShowCommand`.
struct MoveToScratchpadCommand final
{
};

/// Practical first subset of Sway/i3-like commands.
using Command = std::variant<
    ExecCommand,
    ReloadCommand,
    ExitCommand,
    KillCommand,
    FocusCommand,
    MoveCommand,
    MoveContainerToWorkspaceCommand,
    MoveWorkspaceToOutputCommand,
    SplitCommand,
    LayoutCommand,
    WorkspaceCommand,
    FullscreenCommand,
    FloatingCommand,
    ResizeCommand,
    ModeCommand,
    MarkCommand,
    UnmarkCommand,
    TreeCommand,
    BorderCommand,
    ShowMarksCommand,
    MovePositionCommand,
    ScratchpadShowCommand,
    MoveToScratchpadCommand>;

/// Parses one Sway/i3-like command line into a typed command.
[[nodiscard]] std::expected<Command, Error> parse_command(std::string_view text);

/// Returns a stable diagnostic name for a typed command.
[[nodiscard]] std::string_view command_name(const Command& command) noexcept;

} // namespace yucca::core
