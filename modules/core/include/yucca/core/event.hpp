#pragma once

#include "yucca/core/classification.hpp"
#include "yucca/core/command.hpp"
#include "yucca/core/types.hpp"

#include <optional>
#include <string>
#include <variant>

namespace yucca::core
{

/// Event emitted after backend discovery of a top-level window.
struct WindowDiscoveredEvent final
{
    WindowId window;
    WindowFacts facts;
    /// Native workspace membership observed with `facts`, when available.
    std::optional<std::string> workspace_hint;
};

/// Event emitted after a managed or pending window disappears.
struct WindowDestroyedEvent final
{
    WindowId window;
};

/// Event emitted when a registered binding is pressed.
struct HotkeyPressedEvent final
{
    std::string binding;
    std::optional<WindowId> foreground_window;
};

/// Event emitted when focus should move to, or has moved to, a managed
/// window.
///
/// The event carries a discriminator so the runtime can tell whether the
/// underlying OS foreground state is already in sync, or whether the
/// controller still has to drive `SetForegroundWindow` itself.
///
/// `foreground_already_changed` is `true` when the OS has already moved
/// foreground to `window` and the event merely reports that fact (e.g. an
/// `EVENT_SYSTEM_FOREGROUND` hook on Windows, or any compositor-driven
/// focus notification on a future backend). The controller updates its
/// internal model in that case but MUST NOT call back into
/// `backend.focus_window`, because doing so would synthesize another
/// foreground change, which would re-fire the same hook, which would
/// re-enqueue another `WindowFocusedEvent`, and so on. Two windows
/// queued in lockstep are enough to spin that loop into a hard storm.
///
/// `foreground_already_changed` is `false` when something inside Yucca
/// requested focus but the OS has not yet moved foreground -- e.g. a
/// click on the non-activating tab-strip overlay. In that case the
/// controller calls into the backend so the request is honored.
struct WindowFocusedEvent final
{
    WindowId window;
    bool foreground_already_changed = false;
};

/// Event emitted after a native mouse drag of a managed tiled window.
struct WindowDragCompletedEvent final
{
    WindowId window;
    Rect rectangle;
    Point cursor;
};

/// Event emitted after a native mouse resize of a managed tiled window.
struct WindowResizeCompletedEvent final
{
    WindowId window;
    Rect rectangle;
};

/// Event emitted when a managed native window is minimized or restored.
struct WindowMinimizedChangedEvent final
{
    WindowId window;
    bool minimized{false};
};

/// Event emitted when native maximize state changes outside Yucca.
struct WindowMaximizedChangedEvent final
{
    WindowId window;
    bool maximized{false};
};

/// Event emitted when the native workspace/desktop changes outside Yucca.
struct WorkspaceActivatedEvent final
{
    std::string name;
};

/// Event emitted by IPC or config bindings after command parsing.
struct CommandReceivedEvent final
{
    Command command;
};

/// Event requesting reconciliation with actual Windows state.
struct ReconcileRequestedEvent final
{
};

/// Event requesting reapplication of the current layout snapshot.
struct LayoutReapplyRequestedEvent final
{
    /// Force backend placement even when the WM model's desired snapshot is
    /// unchanged. Native move/size/location events use this to correct drift.
    bool force{true};
};

/// Event emitted when the native message pump is shutting down.
struct ExitRequestedEvent final
{
};

/// Typed event queue payload for the future single-owner WM actor.
using Event = std::variant<
    WindowDiscoveredEvent,
    WindowDestroyedEvent,
    HotkeyPressedEvent,
    WindowFocusedEvent,
    WindowDragCompletedEvent,
    WindowResizeCompletedEvent,
    WindowMinimizedChangedEvent,
    WindowMaximizedChangedEvent,
    WorkspaceActivatedEvent,
    CommandReceivedEvent,
    ReconcileRequestedEvent,
    LayoutReapplyRequestedEvent,
    ExitRequestedEvent>;

} // namespace yucca::core
