#pragma once

#include "yucca/core/classification.hpp"
#include "yucca/core/error.hpp"
#include "yucca/core/event.hpp"
#include "yucca/core/types.hpp"

#include <concepts>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace yucca::platform
{

/// Backend-level recoverable error from OS interaction.
struct BackendError final
{
    core::ErrorCode code{core::ErrorCode::invalid_argument};
    std::string message;
};

/// Platform-neutral snapshot of one discovered native window.
struct NativeWindowSnapshot final
{
    core::WindowId id;
    core::WindowFacts facts;
    /// Optional workspace the window currently belongs to according to
    /// the OS (e.g., the Yucca workspace name mapped to the window's
    /// Windows Virtual Desktop). Empty when the backend cannot resolve
    /// the membership or when no mapping has been established yet.
    /// Runtime uses this to adopt the window's existing desktop on
    /// initial discovery instead of force-routing it to the active
    /// workspace.
    std::optional<std::string> workspace_hint;
};

/// Platform-neutral snapshot of a monitor work area.
struct MonitorSnapshot final
{
    core::MonitorId id;
    core::Rect work_area;
    bool primary{false};
};

/// Binding key the backend should register as a global hotkey.
struct HotkeyBinding final
{
    std::string key;
    bool allow_repeat{false};
};

/// Per-binding registration result so unsupported/conflicting keys are visible.
struct HotkeyRegistrationResult final
{
    std::string key;
    bool registered{false};
    std::string message;
};

/// Per-window layout result so dead/elevated windows do not hide partial failure.
struct PlacementResult final
{
    core::WindowId window;
    bool applied{false};
    std::string message;
};

/// Backend placement mode for distinguishing drift correction from model diffs.
struct LayoutApplyOptions final
{
    bool force{false};
    /// Color to paint the focus border with on this apply. Backends
    /// that maintain an overlay (Win32 today) compare against the
    /// previously applied value and recreate the overlay brush only on
    /// change, so callers may pass the same value every apply without
    /// triggering GDI churn. Defaults to red to preserve the original
    /// hardcoded behavior for any backend that ignores the field.
    core::Color focus_border_color{.red = 255, .green = 0, .blue = 0};
};

/// Native workspace membership used by platform backends that expose OS-level
/// workspaces, such as Windows Virtual Desktops.
struct WorkspaceDesktopSnapshot final
{
    std::string name;
    std::vector<core::WindowId> windows;
    bool active{false};
};

/// Post-sync report from a workspace synchronization call.
///
/// `failed_window_moves` lists windows the backend was unable to relocate to
/// their requested workspace's native desktop (for Win32: COM refusals from
/// UWP frames, elevated processes, etc.). The list is empty on a fully
/// successful sync and on backends that do not expose native workspaces. The
/// runtime uses this to roll back the engine's workspace assignment for the
/// listed windows so the model stays consistent with what the user actually
/// sees on screen.
///
/// Backends that succeed but cannot identify the per-window cause of a
/// failure should still report at least `BackendError`-level failure via the
/// `std::expected` channel; this report is for partial-success cases only.
struct WorkspaceSyncReport final
{
    std::vector<core::WindowId> failed_window_moves;
};

/// Compile-time backend contract used by the runtime controller.
template<typename Backend>
concept BackendLike = requires(
    Backend& backend,
    std::span<const HotkeyBinding> hotkeys,
    std::span<const core::Placement> placements,
    LayoutApplyOptions layout_options,
    std::span<const WorkspaceDesktopSnapshot> workspace_desktops,
    core::WindowId window,
    std::string_view command_line
) {
    /// Enumerates candidate top-level windows without mutating core state.
    {
        backend.enumerate_windows()
    } -> std::same_as<std::expected<std::vector<NativeWindowSnapshot>, BackendError>>;

    /// Enumerates physical monitor work areas in effective pixels.
    {
        backend.enumerate_monitors()
    } -> std::same_as<std::expected<std::vector<MonitorSnapshot>, BackendError>>;

    /// Registers all unique hotkeys required by the active config.
    {
        backend.register_hotkeys(hotkeys)
    } -> std::same_as<std::expected<std::vector<HotkeyRegistrationResult>, BackendError>>;

    /// Blocks or polls for native events, depending on the backend.
    {
        backend.poll_events()
    } -> std::same_as<std::expected<std::vector<core::Event>, BackendError>>;

    /// Synchronizes logical workspaces with native platform workspaces when
    /// supported. Backends without native workspace support may treat this as a
    /// successful no-op and return an empty `WorkspaceSyncReport`.
    ///
    /// Per-window relocation failures (e.g., Windows refusing
    /// `MoveWindowToDesktop` for a UWP frame) are surfaced via
    /// `WorkspaceSyncReport::failed_window_moves` so the runtime can revert the
    /// engine's workspace assignment for those windows and keep the model
    /// consistent with what is actually visible.
    {
        backend.sync_workspaces(workspace_desktops)
    } -> std::same_as<std::expected<WorkspaceSyncReport, BackendError>>;

    /// Returns the Yucca workspace currently active per the native
    /// desktop, given the workspace list the runtime knows about. Used at
    /// startup so the daemon adopts the user's already-active desktop
    /// instead of force-switching to whichever workspace happens to be
    /// declared first in the config. Empty optional means the backend has
    /// no useful hint; backends without native workspaces return
    /// `std::nullopt` (treated as no-op by the runtime).
    {
        backend.current_native_workspace(workspace_desktops)
    } -> std::same_as<std::expected<std::optional<std::string>, BackendError>>;

    /// Returns the native workspace currently containing one known window.
    /// Empty means the backend cannot resolve native membership.
    {
        backend.native_workspace_for_window(window)
    } -> std::same_as<std::expected<std::optional<std::string>, BackendError>>;

    /// Applies a complete placement snapshot. Partial failures are reported.
    {
        backend.apply_layout(placements, layout_options)
    } -> std::same_as<std::expected<std::vector<PlacementResult>, BackendError>>;

    /// Attempts to synchronize OS focus with logical focus.
    { backend.focus_window(window) } -> std::same_as<std::expected<void, BackendError>>;

    /// Requests a graceful close for a native window.
    { backend.kill_window(window) } -> std::same_as<std::expected<void, BackendError>>;

    /// Launches a process without blocking the window-manager actor.
    { backend.run_process(command_line) } -> std::same_as<std::expected<void, BackendError>>;
};

} // namespace yucca::platform
