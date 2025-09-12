#pragma once

#include "yucca/core/types.hpp"

#include <string>
#include <variant>
#include <vector>

namespace yucca::core
{

/// Requests applying a complete layout snapshot through the backend.
struct ApplyLayoutEffect final
{
    std::vector<Placement> placements;
};

/// Requests synchronizing Windows foreground focus with logical focus.
struct FocusWindowEffect final
{
    WindowId window;
};

/// Requests notifying the backend that a window has lost logical focus.
///
/// Emitted as the partner of `FocusWindowEffect` whenever logical focus
/// shifts from one managed window to another, so the backend can erase
/// per-window focus chrome (border, taskbar accent) without re-deriving
/// focus state from polling. The runtime controller forwards this to
/// backends that opt in; backends that have no need (e.g., the fake
/// backend in tests) simply record the call.
struct UnfocusWindowEffect final
{
    WindowId window;
};

/// Requests closing a managed window.
struct KillWindowEffect final
{
    WindowId window;
};

/// Requests non-blocking process launch.
struct RunProcessEffect final
{
    std::string command_line;
    bool always{false};
};

/// Requests re-reading desktop state from the backend.
struct RequestReconcileEffect final
{
};

/// Requests the runtime re-read its config from disk and re-apply
/// layout options, workspace names, hotkey registrations, and
/// startup commands. Emitted by the `reload` command. Distinct from
/// `RequestReconcileEffect` because the latter only re-enumerates
/// the existing window set; it does not touch the config file at all.
struct RequestReloadConfigEffect final
{
};

/// Requests the runtime serialise the engine's current state
/// (active workspace, per-workspace window list with floating /
/// minimised / fullscreen flags, focus pointers) to its
/// diagnostics stream. Emitted by the `tree` command. Useful for
/// "what does Yucca think it manages right now" debugging when
/// the OS-side and Yucca-side pictures disagree (e.g., a leftover
/// window whose HWND Yucca is still holding even though the user
/// thinks it's gone). The actual rendering format is owned by the
/// runtime since the diagnostics stream is also runtime-owned.
struct DumpStateEffect final
{
};

/// Requests graceful process shutdown.
struct RequestExitEffect final
{
};

/// Announces a binding mode switch.
struct ChangeModeEffect final
{
    std::string mode;
};

/// Side effects produced after state mutation.
using Effect = std::variant<
    ApplyLayoutEffect,
    FocusWindowEffect,
    UnfocusWindowEffect,
    KillWindowEffect,
    RunProcessEffect,
    RequestReconcileEffect,
    RequestReloadConfigEffect,
    DumpStateEffect,
    RequestExitEffect,
    ChangeModeEffect>;

} // namespace yucca::core
